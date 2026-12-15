# orderbook

A limit order book and matching engine in modern C++ (C++20): price-time priority, limit / market / IOC / FOK orders, cancel and modify, sub-microsecond latency, and a test suite that checks the optimized engine against a brute-force reference model on 100,000 random operations.

```
== Aggressive buy 120 @ 10020 sweeps two ask levels
    TRADE  taker #6 BUY   maker #4  80 @ 10010
    TRADE  taker #6 BUY   maker #5  40 @ 10020

     bid qty      bid | ask      ask qty
         150     9990 | 10020    110
         200     9980 |
```

## Features

- **Price-time priority (FIFO) matching**: better price first, then earlier arrival. Trades execute at the resting order's price.
- **Order types**: limit (GTC), market, immediate-or-cancel, fill-or-kill. FOK checks available liquidity first and leaves the book untouched if it can't fill completely.
- **Cancel** in O(1) after the id lookup.
- **Modify** follows exchange semantics. Reducing size at the same price keeps queue position. Raising size or changing price is a cancel/replace: the order loses priority and can trade immediately if the new price crosses.
- **Multi-symbol engine**: `MatchingEngine` routes to one book per instrument, with order ids unique across the engine (cancel and modify need only the id, like a real order-entry protocol).
- **Validation**: rejects zero quantity, non-positive limit prices, duplicate ids and unknown ids with a typed reason. Nothing throws on the hot path.

## Design

```
OrderBook
├── bids_   std::map<Price, PriceLevel, std::greater>   best bid = begin()
├── asks_   std::map<Price, PriceLevel, std::less>      best ask = begin()
├── index_  std::unordered_map<OrderId, Order*>         O(1) cancel / modify lookup
└── pool_   OrderPool (chunked free list)               no malloc on the hot path

PriceLevel: total_qty, count, head ⇄ order ⇄ order ⇄ tail   (intrusive doubly linked list)
```

| Operation | Complexity | Notes |
|---|---|---|
| Add, no cross, existing level | O(log L) | L = number of price levels; the map lookup dominates |
| Add, new level | O(log L) | one map node allocation |
| Cancel | O(1) average + O(log L) if the level empties | id → `Order*` → unlink; level totals updated in place |
| Match | O(F + levels touched) | F = number of fills |
| Best bid / ask | O(1) | `begin()` of each map |
| FOK check | O(levels needed) | stops as soon as enough liquidity has been counted |

Key decisions, and why:

- **Integer prices (ticks).** Floating-point equality makes price-level lookup unreliable. Every real venue uses integer ticks.
- **Intrusive linked lists.** The `prev`/`next` pointers live inside `Order`, so removing an order from the middle of a queue is a pointer swap. There are no separate list nodes, and no iterator invalidation to track.
- **Object pool.** Orders come from preallocated chunks with an intrusive free list. After warm-up, adding and removing orders never calls `malloc`/`free`, which removes a major source of tail-latency spikes.
- **Caller-owned trade buffer.** `submit()` appends to a `std::vector<Trade>&` that the caller reuses, so steady-state matching does zero allocations.
- **Single-threaded by design.** Real engines shard by instrument and run one book per core, fed by a lock-free queue. A mutex inside the book would add latency to every operation to solve a problem the architecture avoids.
- **`std::map` for levels.** It's a red-black tree. That's fine for sparse books, but it's a pointer-chasing structure. A flat array indexed by tick offset is the usual next step when the price band is bounded (see *Extensions*).

## Build and test

Requires CMake ≥ 3.20 and a C++20 compiler (GCC 11+, Clang 14+, Apple Clang 15+). GoogleTest comes from the system (apt/brew) if installed, otherwise CMake fetches it automatically.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure    # 59 tests
./build/lob_demo                               # walkthrough
./build/lob_bench                              # latency benchmark
```

Sanitizer build (AddressSanitizer + UndefinedBehaviorSanitizer):

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DLOB_SANITIZE=ON && cmake --build build-asan -j
ctest --test-dir build-asan
```

## Testing

59 GoogleTest cases in four suites:

| Suite | What it covers |
|---|---|
| `OrderBookTest` | resting, price priority, time priority, partial fills on both sides, multi-level sweeps, cancel at head/middle/tail, level cleanup, modify keeping and losing priority, modify into the spread, rejects, depth snapshots, 100k-order pool reuse |
| `OrderTypesTest` | market sweeps and never resting; IOC partial fills; FOK all-or-nothing, including the exact-liquidity boundary and leaving the book untouched on reject |
| `MatchingEngine` | symbol registry, book isolation, engine-wide unique ids, routing cancel/modify by id, forgetting filled orders, trade statistics |
| `Differential` | **20 seeds × 5,000 random operations** (limits, markets, IOC, FOK, cancels, modifies, invalid and duplicate orders) applied to both the real book and a deliberately naive reference model (a flat vector scanned linearly). After **every** operation it requires identical trades, identical results, identical depth on both sides, and passing internal invariants. |

`check_invariants()` walks every structure and checks that they agree: linked-list integrity, level totals and counts, strictly increasing time priority inside each level, an index that matches the book exactly, pool live count, and a book that is never crossed.

The differential test was checked against a planted bug: making size-down modifies lose queue priority makes it fail on 6 of 20 seeds within milliseconds, along with the targeted unit test. CI runs the suite on GCC and Clang (Linux), Apple Clang (macOS), and under ASan + UBSan.

## Benchmarks

`lob_bench` runs each scenario twice over an identical pre-generated op stream:

1. **Latency pass.** Every operation is timed individually with `steady_clock`, giving the full distribution per operation type.
2. **Throughput pass.** The same stream is replayed on a fresh book with no per-op timers.

Random number generation and workload decisions happen before timing, so only the book is measured. The clock-read overhead (about 25–40 ns depending on the machine) is measured and printed, and it's included in the per-op numbers.

| Scenario | Workload |
|---|---|
| `insert` | 1M passive limit orders spread over ~2,000 price levels (the book grows to 1M orders) |
| `cancel` | cancel all 1M orders of that deep book in random order (worst case for cache locality) |
| `mixed` | realistic flow around a random-walking mid: 50% quotes near the touch, 35% cancels, 10% aggressive IOC/market orders, 5% modifies, on a ~10k-order steady-state book |

<!-- BENCH_RESULTS -->
**MacBook Air (Apple Silicon)**, GCC 11.4 `-O3`, running in an ARM64 Linux VM, 1M ops per scenario. Latency in nanoseconds. The ARM generic timer ticks every ~42 ns, so values are quantized to multiples of it.

| Scenario / op | p50 | p90 | p99 | p99.9 | Throughput |
|---|---|---|---|---|---|
| mixed: all ops | 83 | 125 | 209 | 292–2,125 | **18.8–20.7 M ops/s** |
| mixed: passive add | 83 | 84 | 167 | 2,125 | |
| mixed: crossing add | 125 | 208 | 333 | 2,167 | |
| mixed: cancel | 83 | 125 | 167 | 2,125 | |
| mixed: modify | 83 | 166 | 250 | 2,334 | |
| insert (1M-order book) | 125 | 125 | 500 | 3,125 | 12.4–14.1 M ops/s |
| cancel (1M-order book) | 542 | 667 | 917 | 1,292–5,875 | 4.0–4.2 M ops/s |

Ranges are across three runs. p99.9 is the noisy column: at that depth you're measuring the VM's scheduler as much as the book.

For comparison, a shared 2-vCPU x86-64 cloud VM (GCC 13) gets p50 105 ns / p99 353 ns and 14.1 M ops/s on the mixed workload, and p50 587 ns on deep-book cancels.
<!-- /BENCH_RESULTS -->

**Reading the numbers.** On realistic flow, the median operation takes about 80–100 ns, including 25–40 ns of clock overhead. Deep-book cancels are the slow case: with 1M live orders scattered across ~50 MB, each random cancel misses cache on the hash lookup, the order itself, and its neighbors in the list. Memory latency, not instruction count, sets that number. That's exactly what the extensions below target.

Run `./build/lob_bench --ops 5000000 --csv results.csv` for longer runs or to plot the distributions.

## Extensions

Ordered by expected impact on latency:

1. **Flat price-level array.** For instruments with a bounded price band, index levels by `price - base_tick` in a vector instead of a tree. This makes best-price tracking O(1) amortized and removes pointer chasing in the match loop.
2. **Open-addressing order index.** Replace `std::unordered_map` (chained buckets, one allocation per node) with a flat linear-probing table, or a direct-indexed vector when ids are dense. This targets the deep-book cancel number.
3. **Lock-free SPSC ingress queue and a market-data publisher thread**, giving one matching thread per core with no locks.
4. **ITCH 5.0 replay**: feed real NASDAQ historical data through the book and compare against published top-of-book.
5. More order behavior: self-trade prevention, stop and stop-limit orders, iceberg (display quantity), post-only.

## Layout

```
include/lob/
  types.hpp            # Price, Quantity, Side, OrderType, TimeInForce, Trade, ExecResult
  order.hpp            # Order, PriceLevel (intrusive list), OrderPool
  order_book.hpp       # OrderBook API
  matching_engine.hpp  # multi-symbol routing
src/                   # implementations
tests/                 # GoogleTest suites incl. differential test vs reference model
bench/bench_latency.cpp
examples/demo.cpp
.github/workflows/ci.yml
```
