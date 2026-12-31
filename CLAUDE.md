# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Build & test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cpptest          # demo output for all 4 problems
./build/cpptest_tests    # self-tests (also run by ctest)
ctest --test-dir build --output-on-failure
```

## Source layout

| Area | Files |
| --- | --- |
| Problem 1 (quote handling) | `include/p1_quote/quote.hpp` |
| Problem 2 (risk control) | `include/p2_risk/risk.hpp`, `src/p2_risk/risk.cpp` |
| Problem 3 (return dispatch) | `include/p3_dispatch/dispatch.hpp` |
| Problem 4 (return trigger) | `include/p4_strategy/strategy.hpp` |
| Shared types/helpers | `include/common/types.hpp`, `include/common/utils.hpp` |
| Demo / tests | `main.cpp`, `tests/test_all.cpp` |
| Written design/solution notes | `DESIGN.md` (Chinese, per-problem analysis + design) |

## Implementation notes

- Problem 1: template `printMidPrice(const Quote&)` + a per-broker `QuoteAccess<T>` specialisation (compile-time adapter, no copies, no intermediate struct). New broker = add a `QuoteAccess` specialisation; algorithm untouched. `weightedMidPrice` is a second shared algorithm; `MarketDataC` shows the new-broker path.
- Problem 2: `Risk::check` = global rules then per-account product rules, split into separate classes: `GlobalRisk` (`risk.global().addRule(...)`, applies to all products — that's where the one-line `BannedInstrumentRule("123456.SH")` lives) and `ProductRisk` (`risk.product().addRule(accountId, ...)`, accountId → rule list, unconfigured accounts pass). `RiskRule` interface + concrete rules (ChiNext cap, single-stock weight, no-ChiNext, cancel ratio, no commodity futures, `BannedInstrumentRule`).
- Problem 3: two coexisting implementations — `include/p3_dispatch/dispatch.hpp` (`EventBus` type-indexed pub/sub + `OrderRtnDispatcher`; `Api::onRtnOrder` only calls `dispatch`) and `include/p3_dispatch/observer_dispatch.hpp` (`cpptest::dispatch::observer`: explicit `OrderRtnHandler` interface + named `ModuleOrderRtnHandler<Module>` adapter + `OrderRtnHandlerList`, no lambdas). Modules stay unrelated; adding `ModuleD` is one `subscribe`/`add` call.
- Problem 4: `onMarketData` holds `m_Lock` when calling `sendOrderInternal`, and `onRtnOrder` locks it again — do NOT call `onRtnOrder` synchronously from `sendOrderInternal` (deadlock). Implementation enqueues the synthetic `Filled` return and a worker thread calls `onRtnOrder` after the lock is released, so internal and external paths share one handler.

## Repository state

`README.md` (tracked, 225 lines, Chinese) is the C++ take-home/interview assignment with four problems. The implementation above was added on top of it; the README's own snippets are not compiled.

Note: `README.md` is checked out with CRLF line endings while git `HEAD` stores LF, so `git diff` reports all 225 lines as changed even though the content is identical (`git diff --ignore-cr-at-eol` is empty). Don't "fix" line endings unless asked — and don't mistake that diff for a real edit.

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
