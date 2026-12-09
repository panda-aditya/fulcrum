# Benchmark results

Each run here is the full output of `fulcrum_bench`: a `.json` file with every number and the build, machine and timer it came from, and a `.txt` file with the console table.

| File | What |
|---|---|
| `baseline-windows-msvc.*` | Before the Phase 5 optimization |
| `after-windows-msvc.*` | After it, measured the same way |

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
