# Benchmark results

Each run here is the full output of `fulcrum_bench`: a `.json` file with every number and the build, machine and timer it came from, and a `.txt` file with the console table.

| File | What |
|---|---|
| `baseline-windows-msvc.*` | Before the Phase 5 optimization (commit cd52a5f) |
| `after-windows-msvc.*` | After it (27f4c26), measured the same way |
| `paired-windows-msvc.txt` | The two builds run alternately, six rounds, to separate the change from run-to-run drift |

## Reproducing

```
cmake -S . -B build -DFULCRUM_BUILD_BENCH=ON
cmake --build build --config Release --target fulcrum_bench
build/bench/Release/fulcrum_bench --repeats 5 --json result.json
```

On a single-config generator (Ninja, Makefiles) add `-DCMAKE_BUILD_TYPE=Release` to the first line and run `build/bench/fulcrum_bench`. The harness refuses to call a build valid unless `NDEBUG` is defined and neither the MSVC debug runtime nor the sanitizers are in use.

Conditions for the published runs: laptop on AC power, Windows "Ultimate Performance" power plan, nothing else running, thread pinned to logical core 1, default seed 42, 1,000,000 measured messages after 100,000 warmup, 5 repeats.

## Reading the numbers

- **What a latency is.** The time for one call into fulcrum (`OrderBook::add_order`, `MatchingEngine::submit`, `Venue::submit`, a cancel) on one thread, measured with the CPU's time-stamp counter. It is a service time inside the process, not wire-to-wire latency and not a response time under an arrival schedule.
- **Timer cost is included.** Every per-call number includes the cost of the timer itself, reported as "empty timed region" (about 20 ns here). It isn't subtracted, because subtracting one median from a distribution isn't valid.
- **Freeing the result is not in the latency, but is in the throughput.** The latency pass stops the clock when the call returns; the result (for example a vector of trades) is freed afterwards. The throughput pass times the whole loop, so it includes that.
- **Spread.** Each cell is the median of the repeats, with the lowest and highest in brackets. Differences smaller than that spread are noise.
- **Tails.** P99.99 and max on a laptop mostly measure the operating system (interrupts, scheduling), not fulcrum.
- **The book grows** in the `engine` and `venue` workloads, from about 7,000 to 76,000 resting orders over the run, because most generated cancels name orders that have already filled. The counts at the start and end of each run are in the output.

## The optimization and what it changed

The fill-or-kill check (`MatchingEngine::can_fully_fill`) used to add up every resting order on the opposite side of the book before looking at one, so its cost grew with the book. It now walks orders in place, best first, and stops as soon as the answer is known (commit 27f4c26). Every result hash is the same before and after, so the engine accepts, fills and rejects exactly the same orders.

| `engine-fok` | Before | After |
|---|---|---|
| Throughput | 34,705 calls/s | 4,100,734 calls/s (118×) |
| Fill-or-kill that can't fill, P50 / P99 | 158,719 / 643,071 ns | 70 / 371 ns |
| Fill-or-kill that trades, P50 / P99 | 441 / 317,439 ns | 301 / 995 ns |
| All calls, P99 / P99.9 | 329,727 / 827,391 ns | 843 / 1,319 ns |

The other workloads send no fill-or-kill orders, so the change can't help them. Comparing the two full runs for those is misleading, because the laptop drifts by 5 to 8% between runs: `book`, which runs none of the changed code, came out 5% slower. `paired-windows-msvc.txt` runs the two builds back to back instead, swapping the order each round. Median of six pairs, after divided by before:

| Workload | Throughput | Mean latency | P99 |
|---|---|---|---|
| `book` | 0.989 | 1.005 | 1.053 |
| `engine` | 1.078 | 0.919 | 0.929 |
| `venue` | 0.993 | 0.973 | 0.982 |
| `venue-strict` | 0.997 | 0.994 | 1.000 |

`venue` and `venue-strict` don't change. `book` is about 1% lower in every pair, and `engine` about 8% faster in every pair, although `engine` sends only GTC orders and never reaches the changed check. Both are most likely code layout and inlining shifting when `matching_engine.cpp` changed. Neither is claimed as an effect of the optimization.
