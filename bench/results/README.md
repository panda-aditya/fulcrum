# Benchmark results

Each run here is the full output of `fulcrum_bench`: a `.json` file with every number and the build, machine and timer it came from, and a `.txt` file with the console table.

| File | What |
|---|---|
| `baseline-windows-msvc.*` | Before the Phase 5 optimization (commit cd52a5f) |
| `after-windows-msvc.*` | After it (27f4c26), measured the same way |
| `paired-windows-msvc.txt` | The two builds run alternately, six rounds, to separate the change from run-to-run drift |
| `wsl-gcc.*`, `wsl-gcc-rerun.*` | GCC 15.2 on Linux under WSL2, same laptop, two full runs at e516440 |
| `same-commit-windows-msvc.*` | MSVC at e516440, run the same hour, for a like-for-like compiler comparison |

## Reproducing

```
cmake -S . -B build -DFULCRUM_BUILD_BENCH=ON
cmake --build build --config Release --target fulcrum_bench
build/bench/Release/fulcrum_bench --repeats 5 --json result.json
```

On a single-config generator (Ninja, Makefiles) add `-DCMAKE_BUILD_TYPE=Release` to the first line and run `build/bench/fulcrum_bench`. The harness refuses to call a build valid unless `NDEBUG` is defined and neither the MSVC debug runtime nor the sanitizers are in use.

Conditions for the published runs: laptop on AC power, Windows "Ultimate Performance" power plan, nothing else running, thread pinned to logical core 1, default seed 42, 1,000,000 measured messages after 100,000 warmup, 5 repeats.

## Linux and GCC

Built with GCC 15.2 and libstdc++ (`-O3 -DNDEBUG`) and run on Ubuntu under WSL2, on the same Ryzen 9 8945HS, pinned to core 1, with the same seed, message counts and repeats:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DFULCRUM_BUILD_BENCH=ON
cmake --build build --target fulcrum_bench
build/bench/fulcrum_bench --repeats 5 --core 1 --json result.json
```

**Every result hash matches the MSVC build**, so both compilers accept, fill and reject exactly the same orders.

**The timer is different.** WSL2 runs in a Hyper-V virtual machine, which hides the CPU's invariant-TSC flag, so the harness falls back to `std::chrono::steady_clock`, as it is built to do. Linux reads that clock from the TSC (the kernel's clocksource is `tsc`). Its measured cost is 20 ns per timed region, the same as the TSC timer on Windows.

`wsl-gcc.*`, all calls, median of 5 repeats:

| Workload | Throughput | P50 | P90 | P99 | P99.9 |
|---|---|---|---|---|---|
| `book` | 15.9M calls/s | 70 ns | 100 ns | 240 ns | 411 ns |
| `engine` | 6.2M calls/s | 131 ns | 401 ns | 815 ns | 1.5 µs |
| `engine-fok` | 6.4M calls/s | 110 ns | 341 ns | 703 ns | 1.3 µs |
| `venue` | 3.6M calls/s | 281 ns | 671 ns | 1.5 µs | 3.8 µs |
| `venue-strict` | 17.5M calls/s | 70 ns | 111 ns | 361 ns | 903 ns |

**GCC against MSVC at the same commit.** `same-commit-windows-msvc.*` is MSVC at e516440, run the same hour. GCC throughput divided by MSVC throughput, for each of the two GCC runs:

| Workload | Throughput, run 1 | Throughput, run 2 | Mean latency, run 1 | Mean latency, run 2 |
|---|---|---|---|---|
| `book` | 1.50 | 1.47 | 0.69 | 0.69 |
| `engine` | 2.03 | 1.76 | 0.64 | 0.64 |
| `engine-fok` | 1.68 | 1.71 | 0.66 | 0.55 |
| `venue` | 1.47 | 1.50 | 0.83 | 0.70 |
| `venue-strict` | 1.06 | 1.11 | 0.82 | 0.74 |

The GCC build is faster on every workload that matches orders, by about 1.5 to 2 times, and close to even on `venue-strict`, where almost every order is rejected before it reaches the book. This hasn't been profiled, so the cause isn't known. The two builds differ in compiler, optimization flags (`-O3` against MSVC's `/O2`), standard library, memory allocator and operating system, and any of them could account for it.

**What to be careful of.**

- **These runs weren't made under the controlled conditions of the published Windows runs.** Other programs were open, and the power plan wasn't checked. That applies to the same-commit MSVC run too, which is why it is about 15% slower on `engine` than the published `after-windows-msvc` run.
- **Drift between runs is larger under WSL.** `engine` throughput was 6.2M in one run and 5.4M in the other, and `venue` P99.9 was 3.8 µs and 2.1 µs. Read single-run differences under about 15% as noise.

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
