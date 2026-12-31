# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Build & test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cpptest               # demo output for problems 1-4
./build/cpptest_tests         # self-tests for problems 1-4 (also run by ctest)
./build/cpptest_tests_p5_p6   # self-tests for problems 5-6
./build/cpptest_tests_p7_p10  # self-tests for problems 7-10
ctest --test-dir build --output-on-failure
```

## Source layout

All code lives under `src/`. Each problem is a self-contained directory `src/pN_name/`; headers and implementation sit together. `src/common/` holds only the shared `Order`/`OrderRtn`/`MarketData` types and `toView` helpers. CMake puts `src/` and `src/common/` on the include path (so headers are included as `p5_reservation/reservation_risk.hpp` or `common/types.hpp`; a `.cpp` includes its sibling header by bare name).

| Area | Files |
| --- | --- |
| Problem 1 (quote handling) | `src/p1_quote/quote.hpp` |
| Problem 2 (risk control) | `src/p2_risk/risk.hpp`, `src/p2_risk/risk.cpp` |
| Problem 3 (return dispatch) | `src/p3_dispatch/dispatch.hpp`, `src/p3_dispatch/observer_dispatch.hpp` |
| Problem 4 (return trigger) | `src/p4_strategy/strategy.hpp` |
| Problem 5 (check-and-reserve risk) | `src/p5_reservation/reservation_risk.hpp`, `src/p5_reservation/reservation_risk.cpp` |
| Problem 6 (order return state machine) | `src/p6_state/order_state.hpp`, `src/p6_state/order_state.cpp` |
| Problem 7 (L2 order book rebuild) | `src/p7_orderbook/order_book.hpp`, `src/p7_orderbook/order_book.cpp` |
| Problem 8 (order rate limiter) | `src/p8_ratelimit/rate_limiter.hpp`, `src/p8_ratelimit/rate_limiter.cpp` |
| Problem 9 (bounded queue / backpressure) | `src/p9_queue/bounded_queue.hpp` |
| Problem 10 (slow-consumer fanout) | `src/p10_fanout/fanout.hpp` |
| Shared types/helpers | `src/common/types.hpp`, `src/common/utils.hpp` (under `src/`) |
| Problem statements (all 10) | `README.md` (problems 1-4 from the interview, problems 5-10 authored in this repo) |
| Demo / tests | `src/main.cpp`, `src/tests/test_all.cpp`, `src/tests/test_p5_p6.cpp`, `src/tests/test_p7_p10.cpp` |
| Written design/solution notes | `DESIGN.md` (Chinese, per-problem analysis + design) |

## Implementation notes

- Problem 1: template `printMidPrice(const Quote&)` + a per-broker `QuoteAccess<T>` specialisation (compile-time adapter, no copies, no intermediate struct). New broker = add a `QuoteAccess` specialisation; algorithm untouched. `weightedMidPrice` is a second shared algorithm; `MarketDataC` shows the new-broker path.
- Problem 2: `Risk::check` = global rules then per-account product rules, split into separate classes: `GlobalRisk` (`risk.global().addRule(...)`, applies to all products — that's where the one-line `BannedInstrumentRule("123456.SH")` lives) and `ProductRisk` (`risk.product().addRule(accountId, ...)`, accountId → rule list, unconfigured accounts pass). `RiskRule` interface + concrete rules (ChiNext cap, single-stock weight, no-ChiNext, cancel ratio, no commodity futures, `BannedInstrumentRule`).
- Problem 3: two coexisting implementations — `src/p3_dispatch/dispatch.hpp` (`EventBus` type-indexed pub/sub + `OrderRtnDispatcher`; `Api::onRtnOrder` only calls `dispatch`) and `src/p3_dispatch/observer_dispatch.hpp` (`cpptest::dispatch::observer`: explicit `OrderRtnHandler` interface + named `ModuleOrderRtnHandler<Module>` adapter + `OrderRtnHandlerList`, no lambdas). Modules stay unrelated; adding `ModuleD` is one `subscribe`/`add` call.
- Problem 4: `onMarketData` holds `m_Lock` when calling `sendOrderInternal`, and `onRtnOrder` locks it again — do NOT call `onRtnOrder` synchronously from `sendOrderInternal` (deadlock). Implementation enqueues the synthetic `Filled` return and a worker thread calls `onRtnOrder` after the lock is released, so internal and external paths share one handler.
- Problem 5: `ReservationRisk` pairs check with reservation atomically under a per-account mutex (TOCTOU fix): `tryReserve(Order)` returns a `Reservation{token, accountId}` or invalid; `token` is a random non-zero 64-bit value (unguessable, bound to accountId); `onFilled(token, notional)` moves reserved → used (partial fills); `release(token)` frees the rest. Limits: total + single-instrument notional; unconfigured accounts unlimited. Token ops are idempotent (reservation erased on completion).
- Problem 6: `OrderTracker` state machine keyed by `orderId` with per-order `seq`: `onReturn` applies in-order (buffers gaps in `std::map<seq, OrderRtn>`, drains when filled), ignores duplicates (`seq <= lastAppliedSeq`), rejects invalid transitions (terminal states immutable, `filledQty` monotonic, `qty` immutable after first return, `Filled` beats late `Canceled`, `CancelRejected` clears `cancelPending`). A `requestCancel(orderId)` before the first return survives the first `New` (only the first return itself does not clear `cancelPending`). Invalid transitions still consume that seq. `forget(orderId)` / `trackedOrderCount()` allow cleanup; all methods mutex-protected.
- Problem 7: `OrderBook` keeps two `std::map`s (bids descending, asks ascending) for O(log n) updates and O(1) best price. Single-threaded (documented in header; no internal lock). `applySnapshot` rebuilds (validated atomically: instrument non-empty and matching, seq != 0, prices finite > 0, no crossed book; stale snapshot `seq < lastSeq` rejected even when unsynced); `applyDelta` checks instrument match, applies only `seq == lastSeq + 1`, ignores `seq <= lastSeq`, sets `synced = false` on a gap and stops exposing stale book data until a new snapshot.
- Problem 8: `OrderRateLimiter` token bucket keyed by `(accountId, instrument)` (`accountId == 0` = all accounts, empty instrument = all instruments). Bucket capacity `max(1, qps)` (so sub-1 QPS works); non-finite or <= 0 qps deletes the rule. A single order matches every applicable rule; `tryAcquire` checks all buckets first, then consumes one token from each (none consumed on failure; reuses `m_scratch`, no per-call allocation). Time going backwards grants no tokens and does not rewind `lastRefill`. `canSend` is non-consuming; explicit `nowSeconds` overload for tests; steady_clock in real use.
- Problem 9: `BoundedQueue<T>` ring buffer with `OverflowPolicy::DropOldest` (default, keeps newest) / `DropNewest`, `droppedCount()` cumulative metric (`clear()` does not reset it). On `DropOldest` overflow `m_tail` and `m_head` advance together (tail == head when full).
- Problem 10: `BroadcastFanout<T>` gives each subscriber its own bounded ring; `publish` is non-blocking enqueue so a slow consumer only drops its own stale data (`backlog(id)`, `droppedCount(id)`). Inner `Ring::push` is the single place that handles overflow counting; unsubscribed slots stay as inactive placeholders (ids are never reused).

## Repository state

`README.md` (tracked, Chinese) is the assignment document for all ten problems (problem overview table at the top, then each problem's background/requirements/checkpoints/reference implementation location). Implementation notes for all ten are in `DESIGN.md`; the README's own snippets are not compiled.

Note: `README.md` is checked out with CRLF line endings while git `HEAD` stores LF, so `git diff` reports every line as changed even when the content is identical (`git diff --ignore-cr-at-eol` shows only real edits). Don't "fix" line endings unless asked — and don't mistake the CRLF diff for a real edit.

## Deliverables for every problem (from README)

1. **Compilable** C++ code — concise, clear logic.
2. A written explanation that shows the analysis and reasoning: what the problem tests, candidate designs and why one is better, the solution design.

## Problem 1 — Broker quote handling (`printMidPrice`)

Input: `MarketDataA` (flat fields, `char instrumentId[20]`, `askPrice1..5` etc.) and `MarketDataB` (`std::string code`, array fields `askPrice[5]` etc.), delivered via `onQuoteA` / `onQuoteB` callbacks. Mid price = (申卖价一 + 申买价一) / 2.

Hard constraints:
- **One** `printMidPrice` implementation that handles any number of brokers and never changes when brokers are added.
- It takes **one whole quote object** as its sole parameter — must NOT be unpacked into `(symbol, bid1, ask1)`.
- **No extra memory** may hold/copy the quote: an intermediate struct like `MyMarketData` filled per callback is explicitly the wrong example.
- Extensible so a *new algorithm* over other quote fields can also be written once in the library.
- Performance: the higher the better.

## Problem 2 — Risk control design

Entry point `bool Risk::check(const Order& order)`; `Order` carries `instrumentId`, `accountId` (one account per product), `price`, `qty`.

- Products: A = 创业板 market-value ≤30% of product NAV and single-stock ≤5%; B = no 创业板, cancel ratio ≤50%; C = single-stock ≤10%, no commodity futures.
- Implement `Risk::check` logic and necessary initialization; individual risk rules only need interfaces + comments, not implementations.
- Explain which classes are needed and their public interfaces.
- Must show in code how the system extends easily — specifically, how to add a cross-product rule "no product may trade `123456.SH`" to existing products A/B/C.

## Problem 3 — Order return dispatch

`Api::onRtnOrder(const OrderRtn& rtn)` receives an exchange return and fans it out to `ModuleA`, `ModuleB`, `ModuleC`.

Hard constraints:
- Modules A/B/C (and future D) are completely independent — they must **not** inherit from a shared base class or otherwise be related.
- Adding `ModuleD` must require **no change to `Api`**.
- The order execution system is a single **process**.

## Problem 4 — Synthesized returns for internal orders

`Strategy::onMarketData` (takes `m_Lock`, computes an order, calls `sendOrderInternal` or `sendOrderExternal` depending on the init-time flag `m_orderInternal`) and `Strategy::onRtnOrder` (also takes `m_Lock`, updates positions/log/state) are **given and must not be modified**.

Task: implement `Strategy::sendOrderInternal` so that an internally routed order, treated as immediately filled, triggers the return callback itself. Constraints:
- May add data members / helper functions to `Strategy`; may use the standard library or any third-party library.
- Internal and external routing must behave identically from the strategy's perspective (internal state and logging included).
- Watch out: `onMarketData` already holds `m_Lock` when it calls `sendOrderInternal`, and `onRtnOrder` locks `m_Lock` again — the synthesized callback must not deadlock.
