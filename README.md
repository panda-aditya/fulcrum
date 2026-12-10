# Fulcrum

[![CI](https://img.shields.io/github/actions/workflow/status/panda-aditya/fulcrum/ci.yml?branch=main&label=CI&logo=github)](https://github.com/panda-aditya/fulcrum/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

An order and execution simulator in C++20: a price-time priority limit order book, a matching engine, pre-trade risk controls with position and loss limits, and exact position and P&L keeping, all behind one deterministic venue API. It replays recorded Nasdaq order-level data through that venue and checks its book against the real one after every message, and it puts the same risk checks and position keeping in front of a real broker's paper-trading API.

It is built to be measured rather than claimed. Every message carries a simulated timestamp, and the venue's state is a pure function of the messages it receives, so any session can be replayed bit for bit. A 20,000-event, 8-account stress test checks the risk and accounting invariants after every single event.

**Interactive report: [panda-aditya.github.io/fulcrum](https://panda-aditya.github.io/fulcrum/).** It runs this engine in the browser, compiled to WebAssembly from the same sources: a live order book you can send orders into, the matching rules and risk checks one click at a time, and a replay of the test fixtures that ends on the same hashes the native tests pin. The figures there are checked against this README on every build.

## Status

All six phases are complete: the order book, the matching engine, pre-trade risk with positions and kill switches, replay of recorded Nasdaq order-level data (see [Market data replay](#market-data-replay)), a latency benchmark with one measured optimization (see [Performance](#performance)), and a broker adapter that puts the same risk checks and position keeping in front of Alpaca's paper-trading API (see [Broker adapter](#broker-adapter)). See the [roadmap](#roadmap).

## What's here

| Component | What it does |
|---|---|
| `OrderBook` | Price-time priority book: add, cancel, modify, partial fill, depth queries, per-account open quantity in O(1) |
| `MatchingEngine` | Limit and market orders; GTC, IOC and FOK; replace; partial cancel that keeps queue priority; self-trade prevention (cancel resting or cancel aggressor) |
| `PositionKeeper` | Per-account position, average cost, realized and unrealized P&L in integer ticks, with overflow-checked arithmetic |
| `RiskEngine` | Pre-trade checks with typed reject reasons: order size, notional, worst-case position, price band, rate limit, kill switch |
| `Venue` | Runs risk, matching and positions together: submit, cancel and replace with simulated timestamps; market-order protection; manual and loss-triggered kill switches |
| `broker::BrokerAdapter` | The same `RiskEngine` and `PositionKeeper` in front of a real broker: limit orders, cancel-then-new replace, fills booked once each in the broker's order, a journal that rebuilds the adapter after a restart |
| `OrderGenerator` | Seeded, deterministic Poisson order flow across many accounts, for stress tests and benchmarks |
| `lobster::Replayer` | Replays LOBSTER (Nasdaq order-level) data through the venue and checks the book against LOBSTER's own snapshots after every message; on LOBSTER's free samples for AAPL, AMZN and GOOG, in repair mode, 99.5–99.8% of the judged fills against known orders hit the order Nasdaq filled |

Also:

* **375 GoogleTest cases.** They include boundary tests for every risk check, a property test of the P&L identity over real engine trades, the stress and determinism tests described below, and fault-injection tests that make memory allocations fail to check the order book is left exactly as it was.
* **CI on every push.** A plain GCC build, an AddressSanitizer + UndefinedBehaviorSanitizer build and an MSVC build on Windows, and all three must pass.

## What the venue looks like

From `fulcrum_demo`. Three accounts trade under limits of |position| <= 300, a price band of +/-200 ticks, a 5,000 loss limit for FUND and 3 orders per simulated millisecond for HFT:

```
2. FUND buys 60 @ 10010
  -> Accepted
     TRADE  FUND buys 60 from MM @ 10010

3. FUND tries to buy 300 more: 60 held + 300 would exceed the 300 long limit
  -> Rejected (PositionLimit)

4. HFT fires 4 bids within the same millisecond
  -> Accepted, resting 10
  -> Accepted, resting 10
  -> Accepted, resting 10
  -> Rejected (RateLimited)

5. MM sends SELL 50 @ 9990, which would cross its own bid
  -> Accepted, resting 50
     SELF-TRADE PREVENTED  resting order 1 (100) cancelled instead of trading with its own account

6. ... HFT bids 9900 and MM sells into it
  -> Accepted
     TRADE  HFT buys 10 from MM @ 9900
     KILL SWITCH  FUND hit its loss limit
     KILL CANCEL  resting order 10 pulled

Positions marked at 9900:
  acct    position    avg cost    realized   unrealized     total
  MM           -70      9994.3           0         6600      6600
  FUND          60     10010.0           0        -6600     -6600   [killed]
  HFT           10      9900.0           0            0         0
  net position 0, net P&L 0 (zero-sum: every tick one account makes, another loses)
```

## Architecture

Every message goes through one `Venue`. New orders and replaces are range-checked, then checked by risk against a snapshot of the account's position, open orders and the market. Only orders that pass reach the matching engine. Trades update positions, and the loss check that follows can switch off any account and pull its resting orders. Cancels skip risk and the rate limit, so an account can always pull its own orders.

```mermaid
flowchart LR
    client(["Client message<br/>with simulated timestamp"])

    subgraph venue ["Venue: one instrument, deterministic"]
        range{"Price within<br/>venue range?"}
        risk["RiskEngine::check<br/>against a snapshot of position,<br/>open quantity, reference price<br/>and best bid/ask"]
        engine["MatchingEngine<br/>GTC / IOC / FOK<br/>self-trade prevention"]
        book[("OrderBook<br/>price-time priority")]
        pos["PositionKeeper<br/>average cost, exact P and L"]
        loss{"Loss limit hit?<br/>every account, id order"}
        kill["Kill switch<br/>mass cancel in arrival order"]
        own{"Sender owns<br/>the order?"}
    end

    refused(["Refused<br/>typed reject reason, book untouched"])
    accepted(["Accepted<br/>trades and resting quantity"])

    client -- "submit / replace" --> range
    range -- yes --> risk
    risk -- pass --> engine
    engine <-- "match, rest" --> book
    engine -- trades --> pos
    pos --> loss
    loss -- yes --> kill
    kill -- "cancel resting" --> book
    engine --> accepted
    range -- no --> refused
    risk -- "first failing check" --> refused
    client -- "cancel / reduce: no risk check, no rate limit" --> own
    own -- yes --> book
    own -- no --> refused
```

## Design notes

### Order book

**Prices are integers, not floats.** `Price` is `int64_t`, in whole ticks. Comparing floating-point prices for equality is a classic source of subtle bugs in trading systems, because two prices that should match can differ in their last bit. Integer ticks avoid that entirely. Convert to currency only at the display layer, using the instrument's tick size.

**Time priority uses a sequence number, not a wall-clock timestamp.** Every order gets a monotonically increasing `seq` on arrival. The book's state is a pure function of the *order* in which operations arrive, not *when* they happened to run, which is what makes deterministic replay possible.

**Price levels are `std::list<OrderId>`.** Cancelling an order in the middle of a level needs O(1) removal given an iterator. Every resting order stores the iterator to its own slot, so cancel is O(1) plus the O(log n) lookup of the level.

**Modify keeps time priority only for same-price quantity decreases.** This mirrors real exchanges: shrinking your order doesn't let you cut the queue, but increasing size or moving price sends it to the back.

**The book doesn't match.** It is a data structure with correctness guarantees and will hold a crossed book if you insert crossing orders. Matching is the engine's job, kept separate as it is in a real exchange.

### Matching

**Self-trade prevention is configurable.** By default an incoming order that would trade with its own account's resting order cancels the resting one and keeps matching (`CancelResting`). The alternative, `CancelAggressor`, cancels the rest of the incoming order instead. Fill-or-kill uses the same rule when checking whether it can fill, so the pre-check and the actual matching always agree.

### Risk

**The checks run in a fixed order and the first failure is reported:** unknown account, kill switch, rate limit, order size, reference price, price band, notional, position. The same input always gives the same reason.

**Position limits count the worst case.** A buy is checked as `position + all open buys + this order <= max_long`, as if every open order filled. Exposure can't be built up quietly through resting orders. Fills move exposure from open orders to position, and cancels, including self-trade cancels, release it.

**Notional is measured at the worst price the order could actually fill at.** A sell at 95 facing a stale bid at 150 would fill at 150, so it's checked at 150. Negative prices are handled the same way.

**Market orders never go to the book raw.** They become limit orders at the edge of the price band, clamped to the venue's price range, and risk checks them at that same price. A market order can't sweep stale quotes beyond what risk approved. It never rests: GTC and IOC both behave as IOC, and FOK means all of it within the band or nothing.

**The rate limit runs on simulated time.** It allows at most N orders in any window of W nanoseconds of the message timestamps, so it replays identically. Orders refused by a later check still count toward the limit. Orders refused by the rate limit itself don't, so a throttled account recovers once its window clears.

**Kill switches are checked once per message.** After each message that trades, every account is revalued at the last trade price, in account-id order. Any account at or past its loss limit is switched off and its resting orders are cancelled in arrival order. A trade between two other accounts can trip a third, because it moves the mark.

### Positions and P&L

**Average cost, exact in integers.** Closing c of a position P removes `cost_basis × c / |P|` from the cost basis, rounded toward zero, and books the rest as realized P&L. The identity `realized + unrealized == cash + position × mark` then holds exactly, with no rounding drift. The stress test checks it against independently tracked cash after every event.

**Overflow is checked, never wrapped.** All P&L arithmetic is overflow-checked `int64`, with no `__int128` so it builds on MSVC. The venue refuses position limits that could overflow on a single trade at its maximum price. If realized P&L still overflows over a very long run, the venue halts and refuses every later message instead of carrying on with a ledger that is missing fills.

## Build

Requires a C++20 compiler and CMake 3.16 or later. Configuring downloads GoogleTest (for the tests) and nlohmann/json (for the broker adapter), so the first configure needs network access.

This builds the library, the tests and three programs:

* `fulcrum_demo`, a walkthrough of the book, the engine and the venue
* `fulcrum_replay`, which replays LOBSTER files (see [Market data replay](#market-data-replay))
* `fulcrum_paper`, the paper-trading smoke run (see [Broker adapter](#broker-adapter)). It is built only when libcurl is found, for example from `libcurl4-openssl-dev` on Ubuntu. `-DFULCRUM_BUILD_BROKER=OFF` leaves the broker adapter out entirely.

```bash
cmake -S . -B build
cmake --build build
```

With the benchmark harness (build it in Release for real numbers):

```bash
cmake -S . -B build -DFULCRUM_BUILD_BENCH=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/bench/fulcrum_bench --json result.json   # build/bench/Release/fulcrum_bench.exe on Windows
```

With sanitizers:

```bash
cmake -S . -B build -DFULCRUM_ENABLE_SANITIZERS=ON
cmake --build build
```

## Test

```bash
ctest --test-dir build --output-on-failure
```

On Windows with the Visual Studio generator, add `-C Debug`.

The stress test (`tests/venue_stress_test.cpp`) drives 20,000 seeded events across 8 accounts with different limits. After every event it checks that:

* the book's per-account counters match the resting orders
* worst-case exposure is within every limit
* accounts that are switched off have nothing resting
* P&L matches independently tracked cash exactly
* no account still trading is past its loss limit
* positions net to zero

It also fails if trades, cancels, replaces, self-trade cancels, kills or any of the main reject reasons never actually happen. A second test hashes every result of a session: the same seed must give the same hash, and a different seed a different one.

## Performance

`fulcrum_bench` times every call into the book, the engine or the venue on one thread, using the CPU's time-stamp counter where the OS exposes it, over 1,000,000 seeded messages after 100,000 of warmup. Each figure below is the median of 5 repeats. These are service times inside the process, not wire-to-wire latency, and each includes about 20 ns of timer overhead.

Release build, MSVC, AMD Ryzen 9 8945HS laptop on AC power, pinned to one core:

| Workload | What it drives | Throughput | P50 | P90 | P99 | P99.9 |
|---|---|---|---|---|---|---|
| `book` | `OrderBook` adds and cancels, no matching | 10.6M calls/s | 110 ns | 140 ns | 210 ns | 531 ns |
| `engine` | `MatchingEngine`, GTC limit orders and cancels | 3.7M calls/s | 230 ns | 481 ns | 895 ns | 1.5 µs |
| `engine-fok` | as `engine`, with 20% fill-or-kill | 4.1M calls/s | 190 ns | 441 ns | 843 ns | 1.3 µs |
| `venue` | the full path: risk check, matching, positions | 2.8M calls/s | 281 ns | 791 ns | 1.4 µs | 2.7 µs |
| `venue-strict` | the venue with tight limits: 99% rejected | 17.2M calls/s | 80 ns | 110 ns | 311 ns | 943 ns |

In `venue`, an order that trades takes 683 ns at P50 and 1.6 µs at P99. One that rests without trading takes 271 ns at P50.

**The optimization.** The first baseline showed `engine-fok` at 34.7k calls/s against 3.4M for `engine`. A fill-or-kill that couldn't fill took 159 µs at P50: the check that decides whether it can fill added up every resting order on the opposite side of the book first. It now walks orders best first and stops once the answer is known. `engine-fok` went from 34.7k to 4.1M calls/s, and that P50 from 159 µs to 70 ns. Every replay and benchmark hash is unchanged, so the same orders are accepted and filled. The other workloads send no fill-or-kill orders. Run back to back against the old build, `venue` stays within 1%.

**Linux and GCC.** The same laptop running Ubuntu under WSL2, built with GCC 15.2. Every result hash matches the MSVC build:

| Workload | Throughput | P50 | P90 | P99 | P99.9 |
|---|---|---|---|---|---|
| `book` | 15.9M calls/s | 70 ns | 100 ns | 240 ns | 411 ns |
| `engine` | 6.2M calls/s | 131 ns | 401 ns | 815 ns | 1.5 µs |
| `engine-fok` | 6.4M calls/s | 110 ns | 341 ns | 703 ns | 1.3 µs |
| `venue` | 3.6M calls/s | 281 ns | 671 ns | 1.5 µs | 3.8 µs |
| `venue-strict` | 17.5M calls/s | 70 ns | 111 ns | 361 ns | 903 ns |

Against MSVC on the same commit, run the same hour, the GCC build has 1.5 to 2 times the throughput on every workload that matches orders, and about the same on `venue-strict`. The cause hasn't been profiled. Under WSL the timer is `steady_clock`, because the virtual machine hides the invariant-TSC flag, and runs drift more: up to about 15% between two full runs.

The full tables, the build and machine details, the paired before/after runs, the Linux runs, and how to reproduce them are in [`bench/results/`](bench/results/README.md).

## Market data replay

`fulcrum_replay` reads a [LOBSTER](https://lobsterdata.com) message file (every order submission, cancel and execution on Nasdaq for one stock and day) and pushes it through the venue. After every message it compares the venue's top N price levels with LOBSTER's orderbook file, which holds the real book at that moment.

* **Executions are matched, not copied.** Each visible execution becomes an immediate-or-cancel order from a separate account at the execution price and size, so the matching engine decides which resting order fills. It counts as agreeing only when that is the order LOBSTER names, at its price and size.
* **Partial cancels keep their place in the queue,** as they do on Nasdaq, through `Venue::reduce`. With `replace` instead, which sends the order to the back, row agreement on the generated fixture falls from 100% to 16%.
* **Orders from before the file are anonymous.** LOBSTER files start mid-session, so the first orderbook row becomes anonymous liquidity at each level. Fills against it are reported as unverifiable, never as agreeing, because the real identity of those orders isn't in the data.
* **The file only shows N levels, and so do its messages.** A LOBSTER file of N levels leaves out every message priced beyond the N-th level at the time. Applying that rule to LOBSTER's 50-level AAPL sample gives its 10-level sample back, line for line (72,928 of 72,928 in the first hour). So when a price comes into view, its depth is set from the orderbook row: anonymous liquidity is added at the back, or quantity is taken from the back of the queue for orders cancelled out of sight. When a later event shows a guess took from the wrong order, it is corrected from the back of the queue. Only orders that rested while their price was out of view, or that a guess cut, get this leniency: a size that doesn't add up for any other order is counted as inconsistent. A fill that a guess decided (it landed on such an order, or on an order a guess had cut) is counted as not judged, never as agreeing. Each of these is counted. For a message file that holds every message (the generated complete fixtures, not LOBSTER's own files), `--complete` turns all of this off, so a wrong book beyond the visible levels shows up as a disagreeing row.
* **The fills of one sweep are judged together.** LOBSTER doesn't always list the fills from one marketable order in queue order. Fills at the same nanosecond against the same side still go through the engine one at a time, so the book is checked after each, but they agree when the sweep as a whole filled exactly the orders and sizes the file names.
* **Queue order follows Nasdaq's order numbers.** Orders entered before the open reach the file as new submits in its first seconds, behind orders with higher reference numbers that they are really ahead of. The replay cancels those later orders and resubmits them behind, so the venue sees Nasdaq's queue order while its own priority stays arrival order.
* **Divergence is reported, not hidden.** The output gives the first row that disagrees and the first wrong fill, and counts everything it skipped or guessed. With `--repair`, a row that disagrees is counted and the book is then set to it, so one wrong guess doesn't carry through the rest of the day and every message is judged from the real book.
* **Integers end to end.** Times are parsed from the text into nanoseconds (LOBSTER sometimes prints more than nine decimals; those are rounded to the nearest nanosecond) and prices stay in LOBSTER's units (dollars × 10,000), so nothing passes through a float. The replay hash uses an explicit little-endian encoding, and the pinned values must hold on MSVC and on GCC in CI.

On the fixtures in `tests/data/lobster/`:

| Fixture | Messages | Rows agreeing | Executions agreeing | Unverifiable |
|---|---|---|---|---|
| hand-written, every message type, each row worked out by hand | 21 | 20 / 20 | 4 / 4 | 3 |
| generated by `tools/gen_lobster_fixture.py` from its own Python book | 3,000 | 2,999 / 2,999 | 639 / 639 | 30 |
| the same stream with what a 5-level LOBSTER file leaves out left out (`--windowed`) | 2,191 | 2,190 / 2,190 | 639 / 639 | 30 |

Over 40 more windowed streams (seeds 1 to 8 at 1, 2, 3, 5 and 10 levels, 20,000 messages each), every row and every judged fill agrees in all 40, and 35 agree in full; in the other five, between 1 and 34 fills were decided by a guess and not judged. Over 480 shorter ones (seeds 1 to 160 at 1, 2 and 3 levels, 3,000 messages each), 770,303 of 771,551 rows agree and 26 fills don't, in 18 streams: a lost cancel the replay guessed wrong can still leave a queue in the wrong order where the feed's later messages don't show which orders really rest.

### On real data

LOBSTER's free samples ([lobsterdata.com](https://lobsterdata.com/info/DataSamples.php)) cover 2012-06-21: five stocks for the full day at 10 levels, and AAPL, MSFT and SPY for the first hour at 50 levels. They aren't in the repository. Replayed on GCC 15 (Release):

| Sample | Messages | Strict: rows agreeing | Strict: best bid and ask | Strict: fills agreeing | Repair: rows disagreeing | Repair: fills agreeing | Repair: fills not judged |
|---|---|---|---|---|---|---|---|
| AAPL, 10 levels | 400,391 | 97.0% | 98.5% | 98.9% | 14 | 99.5% | 676 |
| AMZN, 10 levels | 269,748 | 98.8% | 99.5% | 99.3% | 7 | 99.5% | 326 |
| GOOG, 10 levels | 147,916 | 98.0% | 99.0% | 98.3% | 2 | 99.6% | 96 |
| INTC, 10 levels | 624,040 | 2.6% | 39.6% | 82.4% | 470 | 95.4% | 2,404 |
| MSFT, 10 levels | 668,765 | 3.8% | 52.1% | 89.5% | 473 | 95.7% | 2,485 |
| AAPL, 50 levels, first hour | 91,997 | 85.3% | 95.4% | 98.3% | 5 | 99.8% | 0 |
| MSFT, 50 levels, first hour | 141,507 | 0.6% | 53.7% | 87.9% | 135 | 96.1% | 73 |
| SPY, 50 levels, first hour | 1,154,737 | 0.0% | 20.1% | 65.0% | 2,002 | 93.2% | 863 |

Strict runs on its own book from the first row to the end, so one wrong guess stays until the price it sits at leaves view. Repair judges each message from the real book: across the eight files, between 1 in 74,000 messages (GOOG) and 1 in 580 (SPY) leaves a book that disagrees. Fills agreeing is the share of judged fills against orders the replay knows that hit the order LOBSTER names; fills a guess decided are shown apart, and fills against anonymous liquidity are reported separately by the tool.

What still disagrees comes from things the files can't settle:

* **Queue position of anonymous liquidity.** INTC ($27.50), MSFT ($31) and SPY ($136) trade at a one-cent tick with deep queues: their best levels hold thousands of shares from before the file or from out of view, in an order the data doesn't give. A fill that LOBSTER names inside that liquidity can land on a different order here. AAPL ($586), AMZN ($224) and GOOG ($580) have short queues and agree most.
* **Which order a lost cancel took.** When a price comes back into view smaller than it left, the replay can't know which order was cancelled. It takes the latest and repairs the guess when an event for that order appears. A fill decided by such a guess is not judged. A wrong guess can also leave the wrong orders resting with the right depth: after each run of fills, the replay compares what it holds for each order with what the feed's own messages leave it, and gives the excess back to orders a guess cut. Where the messages don't show it, later fills against the wrong orders count as wrong.
* **The open.** For AMZN, INTC, MSFT and SPY the first problem comes within 1.1 seconds of 9:30, while pre-open orders are still being released; on SPY a fill at 9:30:00.036 skips 8,800 shares that rested before the file, which price-time priority can't explain from the data. AAPL's first problem is at 9:31:28 and GOOG's at 11:09:05.

To run one, download and unzip a sample, then:

```bash
./build/fulcrum_replay AAPL_2012-06-21_34200000_57600000_message_10.csv AAPL_2012-06-21_34200000_57600000_orderbook_10.csv [--repair]
```

The replay runs at about 125,000 to 600,000 messages per second on these files, parsing and checking included.

## Broker adapter

`broker::BrokerAdapter` runs every order through the same `RiskEngine` as `Venue`, with positions and P&L from the same `PositionKeeper`, and then sends it to a broker through a `BrokerGateway`. `AlpacaGateway` implements that gateway for Alpaca's paper-trading REST API. Prices stay integer ticks of $0.0001 end to end; decimal strings from the broker are converted exactly or refused.

It is built to fail closed:

* **Orders are disabled until the broker's state is verified.** A fresh start needs the symbol flat with no open orders. A restart rebuilds the adapter from its journal offline, then compares the broker's position and open orders with its own before sending anything.
* **Exposure is never released early.** An order counts against risk from the moment it is sent until the broker says it can't fill any more and every fill it reported is booked. A submit that gets no answer stays reserved until a lookup by `client_order_id` finds it, and no new order is sent while one is unsettled. If it never turns up, an operator clears it with `release_unknown()`, which is journalled.
* **Positions move only on the broker's fills,** read in the broker's order and booked once each. A fill that matches none of the adapter's orders is booked and engages the kill switch. A fill that can't be represented halts the adapter, and only cancels go out after that.
* **Every input and every gateway call and answer is journalled** before the adapter acts on it. A journal write that fails stops the order. Replaying a journal against the recorded answers reproduces the same state, which the tests check with the journal cut after each entry of a submit and of a poll.
* **Only limit orders,** day or IOC. Market and fill-or-kill orders are refused. Replace is cancel-then-new, sent only once the broker confirms the original is done, sized so the whole chain never fills more than asked.

The adapter is tested against a scripted fake broker, including lost answers, failed fill reads, external fills, torn journals and paging edge cases.

### Paper-trading smoke run

`fulcrum_paper` is built when libcurl is found. It places one 1-share buy limit 5% below the bid on a paper account, replaces it a cent lower, cancels it, and checks the journal replays to the same state:

```sh
export APCA_API_KEY_ID=...        # a paper account's keys, from Alpaca's dashboard
export APCA_API_SECRET_KEY=...
./build/fulcrum_paper SPY         # refuses to start unless the account is flat in SPY
```

The endpoint is fixed to `paper-api.alpaca.markets`. Keys are read from the environment, sent only as request headers, and kept out of the journal and the output. Each run writes a new journal and never overwrites an old one, since after a failed run it is the record needed to recover.

A run on a paper account in SPY on 2026-12-10, before the open: with the quote at $718.33 bid and $718.53 ask, it sent a 1-share buy limit at $682.41 (5% below the bid). It replaced the order at $682.40 by cancelling it and, once Alpaca confirmed the cancel, sending the new one, then cancelled that. Alpaca reported both orders cancelled with nothing filled, the fills feed was empty at every poll, and the account ended flat with nothing open. The journal has 29 entries; rebuilding an adapter from that file alone, with Alpaca's recorded answers, gives the same state.

## Run the demo

```bash
./build/fulcrum_demo          # build/Debug/fulcrum_demo.exe on Windows
```

It walks through the order book, the matching engine and then the venue scenario shown above.

## Project structure

```
fulcrum/
├── include/fulcrum/          # public headers
│   ├── types.hpp             # Price, Quantity, AccountId, Timestamp, Side, ...
│   ├── order.hpp
│   ├── trade.hpp
│   ├── order_book.hpp
│   ├── matching_engine.hpp
│   ├── checked_math.hpp      # overflow-checked int64 arithmetic
│   ├── position_keeper.hpp
│   ├── risk_engine.hpp
│   ├── venue.hpp
│   ├── order_generator.hpp
│   ├── lobster.hpp           # LOBSTER message and orderbook readers
│   ├── lobster_replay.hpp    # replay through the venue, scored against the real book
│   └── broker/               # BrokerAdapter, journal, Alpaca gateway and messages
├── src/                      # implementation
├── apps/
│   ├── demo.cpp              # runnable walkthrough
│   ├── replay.cpp            # fulcrum_replay: LOBSTER replay with agreement report
│   └── paper.cpp             # fulcrum_paper: paper-trading smoke run
├── tests/                    # GoogleTest suite, including stress, determinism and golden replay hashes
│   └── data/lobster/         # hand-written and generated LOBSTER fixtures
├── tools/gen_lobster_fixture.py  # fixture generator with its own independent book
├── bench/                    # fulcrum_bench: workloads, latency histogram, TSC stopwatch
│   └── results/              # published baseline and after runs
├── site/                     # the interactive report (Next.js, published to GitHub Pages)
│   └── wasm/                 # the engine's WebAssembly build, its bindings and replay-hash check
├── .github/workflows/
│   ├── ci.yml                # plain, sanitizer and Windows MSVC builds
│   └── pages.yml             # builds, checks and publishes the report
└── CMakeLists.txt
```

## Limitations

* **One instrument per venue,** single-threaded, in process. The broker adapter also trades one symbol on one account.
* **One paper run is recorded,** in SPY before the open, with nothing filled (see [Paper-trading smoke run](#paper-trading-smoke-run)). Beyond that the broker adapter is tested against a fake broker, and `fulcrum_paper` needs your own paper account's keys.
* **P&L is in ticks,** with no fees, funding or currency conversion.
* **A killed account can't send any order, including one that would reduce its position,** until an operator disengages the switch. Cancels still work.
* **Loss limits use the last trade price as the mark,** so a thin market can make them trip late or early.

## Roadmap

* [x] **Phase 1, order book core**: price-time priority book, add/cancel/modify/partial fill, depth queries, synthetic order generator, CI with sanitizers
* [x] **Phase 2, matching engine**: limit/market, GTC/IOC/FOK, trade generation, replace, deterministic replay of identical input
* [x] **Phase 3, risk and positions**: accounts, self-trade prevention, average-cost P&L, pre-trade risk with typed rejects, venue API, kill switches, multi-account stress and determinism tests
* [x] **Phase 4, market data replay**: Nasdaq order-level data in LOBSTER format replayed through the venue, with matching checked against the recorded fills and the book against LOBSTER's own snapshots after every message
* [x] **Phase 5, benchmarking**: per-call latency histograms and throughput for five workloads, golden replay hashes, and one measured optimization (fill-or-kill check, 118× on its workload)
* [x] **Phase 6, broker adapter**: the same risk engine and position keeper in front of Alpaca's paper-trading API, with a journal for restarts and a paper smoke run

## License

MIT. See [LICENSE](LICENSE).
