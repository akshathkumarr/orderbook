# orderbook

A limit order book and matching engine in modern C++ (C++20): price-time priority, limit / market / IOC / FOK orders, cancel and modify, sub-microsecond latency, and a test suite that checks the optimized engine against a brute-force reference model on 100,000 random operations. On top of it sits a **market-making simulator** that runs quoting strategies against informed and noise traders, through the real matching engine.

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
ctest --test-dir build --output-on-failure    # 94 tests
./build/lob_demo                               # walkthrough
./build/lob_bench                              # latency benchmark
./build/mm_sim compare                         # market-making strategies
```

Sanitizer build (AddressSanitizer + UndefinedBehaviorSanitizer):

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DLOB_SANITIZE=ON && cmake --build build-asan -j
ctest --test-dir build-asan
```

## Testing

94 GoogleTest cases:

| Suite | What it covers |
|---|---|
| `OrderBookTest` | resting, price priority, time priority, partial fills on both sides, multi-level sweeps, cancel at head/middle/tail, level cleanup, modify keeping and losing priority, modify into the spread, rejects, depth snapshots, 100k-order pool reuse |
| `OrderTypesTest` | market sweeps and never resting; IOC partial fills; FOK all-or-nothing, including the exact-liquidity boundary and leaving the book untouched on reject |
| `MatchingEngine` | symbol registry, book isolation, engine-wide unique ids, routing cancel/modify by id, forgetting filled orders, trade statistics |
| `Differential` | **20 seeds × 5,000 random operations** (limits, markets, IOC, FOK, cancels, modifies, invalid and duplicate orders) applied to both the real book and a deliberately naive reference model (a flat vector scanned linearly). After **every** operation it requires identical trades, identical results, identical depth on both sides, and passing internal invariants. |
| `Sim*` | the ledger checked by hand, the Avellaneda-Stoikov formula, repeatable seeds, P&L parts adding up to exact cash over 10 seeds, position limits, post-only rejects, no feedback from the strategy's own quotes into the mid it sees, informed flow costing money |

`check_invariants()` walks every structure and checks that they agree: linked-list integrity, level totals and counts, strictly increasing time priority inside each level, an index that matches the book exactly, pool live count, and a book that is never crossed.

The differential test was checked against a planted bug: making size-down modifies lose queue priority makes it fail on 6 of 20 seeds within milliseconds, along with the targeted unit test. CI runs the suite on GCC and Clang (Linux), Apple Clang (macOS), and under ASan + UBSan.

## Market-making simulator

`mm_sim` plays out one-hour sessions event by event. The strategy's quotes go through the same `OrderBook` as everyone else's orders and wait in the same price-time queues, so fills depend on real queue position.

**The market.** A hidden true value follows a random walk that switches between calm and busy periods, with jumps. Four kinds of participant trade around it:

| Participant | Behaviour |
|---|---|
| Other market makers | Post limit orders around where the value was one second ago, and cancel them after a while |
| Noise traders | Send market orders on a random side. They are who a market maker earns from |
| Informed traders | Know the true value, and take any quote that is wrong by more than half a tick. They are who it loses to |
| The strategy under test | Sees only the outside mid, its own inventory and its own volatility estimate. Quotes arrive, and fills are reported back, after a delay (5 ms each way by default) |

**The strategies** ([`strategy.hpp`](include/lob/sim/strategy.hpp)):

- `fixed`: the same distance either side of mid.
- `skew`: a fixed width, with both quotes shifted against the current position.
- `avellaneda-stoikov`: the [Avellaneda and Stoikov (2008)](https://doi.org/10.1080/14697680701381228) quotes, which also widen with volatility. A constant 60 s risk horizon replaces the paper's time-to-close.

### Results

Each strategy's parameters came from a grid search on 100 training seeds. The table uses 400 other seeds. P&L is in tick-shares, after flattening the final position through the book.

| Strategy | Mean P&L | Std dev | Mean / std dev | Losing sessions | RMS position | Avg max drawdown |
|---|---|---|---|---|---|---|
| fixed | 1,763 ± 220 | 4,400 | 0.40 | 32.3% | 59 | 5,108 |
| skew | **4,518 ± 85** | 1,696 | 2.66 | 3.2% | 10 | 852 |
| avellaneda-stoikov | 3,478 ± 51 | **1,014** | **3.43** | **1.0%** | **9** | **686** |

± is one standard error. All strategies face the same seeds. The paired gain over `fixed` is +2,755 ± 219 for `skew` and +1,715 ± 212 for `avellaneda-stoikov`.

![Two charts. Mean profit by quoted half spread rises from a loss at 0.5 ticks to a peak at 1.5 and falls to near zero by 3. Mean profit by latency falls for all three strategies, and the fixed spread loses money at 200 ms.](docs/market_making.png)

*Shaded bands are 95% confidence intervals.*

- **Managing inventory was the biggest improvement.** `fixed` drifts into large positions and then lives or dies by the next price move. Leaning quotes against the position cuts the RMS position by about 6x. It also allows a tighter quote, which wins more flow.
- **The quoted spread is not the profit.** `skew` quotes 1.47 ticks from mid on average but keeps 0.71 per share ten seconds after the fill. Informed traders and stale quotes take the rest. At a half spread of 0.5 it fills 63% more often than at 1.5, and still loses money.
- **Speed is worth money.** Going from 5 ms to 100 ms one way costs `skew` 36% of its P&L.
- **Tuning overstates results.** On the training seeds `skew` scored 4.34 for mean / std dev, against 2.66 on new seeds. `avellaneda-stoikov` went from 4.27 to 3.43, and that reversed their order.
- **Some informed flow helped `skew`.** Its P&L rises until about 10 informed arrivals per second, then falls ([data](docs/data/informed.csv)). One likely reason is that informed traders also clear other makers' stale quotes, which keeps the mid closer to the true value.

### What this does not show

The market is synthetic, and its parameters were chosen by hand, not fitted to real data. The numbers compare strategies inside this model and say nothing about live profit. There are no fees or rebates, other participants do not react to the strategy, and each strategy trades one symbol with one order per side.

### Running it

```bash
./build/mm_sim run --strategy skew --seed 1      # one session, with P&L broken down
./build/mm_sim compare --sessions 400            # the table above
./build/mm_sim tune --sessions 100               # the grid search
./build/mm_sim sweep latency --sessions 400      # CSV; also: spread, informed
```

A simulated hour is about 270,000 events and takes about 40 ms. Every session is reproducible from its seed, and each source of randomness has its own stream, so changing the strategy does not change the arrivals or the price path it faces.

P&L splits exactly into quote edge, inventory and closing cost, and the tests check that the parts add up:

```
P&L                    5304 tick-shares
  quote edge           5687   vs true value at each fill
  inventory            -366   position x change in value
  closing               -17   flattening through the book
```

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
5. **Simulator calibration**: fit arrival rates and price impact to real data instead of choosing them by hand.
6. More order behavior in the engine: self-trade prevention, stop and stop-limit orders, iceberg (display quantity), post-only.

## Layout

```
include/lob/
  types.hpp            # Price, Quantity, Side, OrderType, TimeInForce, Trade, ExecResult
  order.hpp            # Order, PriceLevel (intrusive list), OrderPool
  order_book.hpp       # OrderBook API
  matching_engine.hpp  # multi-symbol routing
  sim/                 # simulator, strategies, P&L ledger, random streams
src/                   # implementations
tests/                 # GoogleTest suites incl. differential test vs reference model
bench/bench_latency.cpp
examples/demo.cpp
apps/mm_sim.cpp        # simulator command line
scripts/plot_sim.py    # draws docs/market_making.png
.github/workflows/ci.yml
```
