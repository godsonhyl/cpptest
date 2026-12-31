# 题目解答与设计说明

> 说明：`README.md` 中包含 10 道题（原面试题 1~4 + 本仓库补充的题 5~10）。
> 本文件给出各题的分析、方案与设计说明。

全部代码为 C++17，可编译、可运行、带自测。

## 构建与运行

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cpptest               # 题 1~4 的演示输出
./build/cpptest_tests         # 题 1~4 自测
./build/cpptest_tests_p5_p6   # 题 5~6 自测
./build/cpptest_tests_p7_p10  # 题 7~10 自测
ctest --test-dir build --output-on-failure
```

代码位置：

| 题目 | 代码 |
| --- | --- |
| 1 行情处理 | `src/p1_quote/quote.hpp` |
| 2 风控设计 | `src/p2_risk/risk.hpp`、`src/p2_risk/risk.cpp` |
| 3 回报分发 | `src/p3_dispatch/dispatch.hpp`、`src/p3_dispatch/observer_dispatch.hpp` |
| 4 回报触发 | `src/p4_strategy/strategy.hpp` |
| 5 共享账户并发风控 | `src/p5_reservation/reservation_risk.hpp`、`src/p5_reservation/reservation_risk.cpp` |
| 6 回报状态机 | `src/p6_state/order_state.hpp`、`src/p6_state/order_state.cpp` |
| 7 L2 盘口重建 | `src/p7_orderbook/order_book.hpp`、`src/p7_orderbook/order_book.cpp` |
| 8 报单限流 | `src/p8_ratelimit/rate_limiter.hpp`、`src/p8_ratelimit/rate_limiter.cpp` |
| 9 有界队列 | `src/p9_queue/bounded_queue.hpp` |
| 10 慢消费者广播 | `src/p10_fanout/fanout.hpp` |
| 公共类型 | `src/common/types.hpp`、`src/common/utils.hpp` |
| 演示 / 自测 | `src/main.cpp`、`src/tests/test_all.cpp`、`src/tests/test_p5_p6.cpp`、`src/tests/test_p7_p10.cpp` |

---

## 题 1：不同券商行情处理

### 对题目的理解

考察点是**在不拷贝行情、不引入中间数据结构的前提下，屏蔽各券商行情结构差异**。
难点在于：`MarketDataA` 的五档价格是散开字段（`askPrice1..5`、`bidPrice1..5`），
而 `MarketDataB` 是数组字段（`askPrice[5]`、`bidPrice[5]`），股票代码一个是
`char[20]`、一个是 `std::string`；但两者语义相同。

### 方案对比

1. **中间结构体 `MyMarketData` 拷贝**（题目明确禁止）：需要额外内存，多一次拷贝，
   不符合要求。
2. **继承公共基类 + 虚函数**：每个券商派生一个适配类。可行，但需要堆上分配对象
   或持有虚表指针，`printMidPrice(const Base&)` 还要通过虚调用读每个字段，
   对高频行情有额外开销；而且“行情结构体”本身不能被继承改造，
   需要包一层。
3. **模板 + 编译期适配（采用）**：为每种行情结构写一个 `QuoteAccess<T>` 特化，
   只描述“如何从该结构里取字段”；`printMidPrice` 是模板函数，参数是完整的行情
   结构体 `const Quote&`。

采用方案 3 的原因：

- 参数就是原始行情结构体本身，**零拷贝、无中间对象**；
- 每个字段的访问都是编译期确定的，**可内联、无虚函数、无堆分配**，
  性能最好；
- 算法和券商数量、券商结构完全解耦：新增券商只需要在它自己的头文件里加一个
  `QuoteAccess<NewQuote>` 特化（`onQuoteC` 一行胶水），`printMidPrice`
  以及任何基于 `quote_access` 的新算法都**不用改**。

### 设计要点

- `quote_access` 命名空间提供统一接口：`symbol`、`bidPrice(q, level)`、
  `askPrice(q, level)`、`bidVolume(q, level)`、`askVolume(q, level)`。
  `level` 从 0 开始（0 = 申买价一/申卖价一，4 = 五档）。
- `MarketDataA` 的散开字段用**成员指针表**按档位索引，不用 `switch`
  或字符串比较；`MarketDataB` 直接用数组下标。
- `symbol` 返回 `std::string_view`，直接指向原结构里的 `char[20]` / `std::string`
  内部缓冲，**不构造 `std::string`、不分配内存**。
- `printMidPrice` 输出时不走 `operator<<` 多次修改 `std::cout`
  （避免多次格式化/锁开销），而是栈上 128 字节缓冲区 + `std::to_chars`
  （可能时），一次性 `std::cout.write`。
- 可扩展性示例：`weightedMidPrice` 用一个算法模板对所有券商通用；
  `MarketDataC` 演示新增券商只加 `QuoteAccess<MarketDataC>` 特化，
  `printMidPrice`、`weightedMidPrice`、`onQuoteA/B/C` 全部复用。

---

## 题 2：风控设计

### 对题目的理解

考察点是**规则与产品解耦、规则可组合、全局规则与产品规则分层**，
入口保持 `bool Risk::check(const Order& order)` 不变。

### 类与职责

| 类 | 职责 | 对外接口 |
| --- | --- | --- |
| `Risk` | 风控入口，组合全局风控与产品风控 | `init(const RiskContext*)`、`global()`、`product()`、`check(const Order&)` |
| `GlobalRisk` | 全局风控：对所有产品生效的规则 | `addRule(unique_ptr<RiskRule>)`、`check(order, ctx)` |
| `ProductRisk` | 产品风控：按账户组织的规则集合 | `addRule(accountId, unique_ptr<RiskRule>)`、`check(order, ctx)` |
| `RiskRule` | 单条风控规则接口 | `name()`、`check(const Order&, const RiskContext&)` |
| `RiskContext` | 风控计算所需只读数据（市值、持仓、撤单率等） | `totalMarketValue`、`positionValue`、`chiNextMarketValue`、`cancelRatio`、`isCommodityFutures` |
| 具体规则 | `BannedInstrumentRule`、`ChiNextMarketValueRule`、`SingleStockWeightRule`、`NoChiNextRule`、`CancelRatioRule`、`NoCommodityFuturesRule` | 实现 `RiskRule` |

### 全局风控 与 产品风控

两者是独立的概念、独立的类，`Risk` 只负责按顺序组合它们：

- **`GlobalRisk`**：对所有产品生效的规则，挂在 `risk.global()` 上。
  题目场景“所有产品都不能交易 `123456.SH`”就是一条全局规则：
  `risk.global().addRule(std::make_unique<BannedInstrumentRule>("123456.SH"));`
  一行代码就覆盖 A/B/C，**不改任何产品配置**。
- **`ProductRisk`**：按产品（`accountId`）组织的规则，挂在 `risk.product()` 上；
  同一产品可注册多条规则，未配置规则的产品默认放行。
- **`Risk::check`**：`全局风控 → 产品风控`，全部通过返回 `true`。
  全局规则先查，成本低且能快速拒绝；未 `init` 时失败关闭返回 `false`。
- 三类职责清晰分离：`GlobalRisk` 只管一个规则列表，`ProductRisk` 只管
  `accountId → 规则列表` 的映射，`Risk` 只管顺序和失败关闭。
- 其它设计要点：浮点阈值比较使用 `1e-12` 容差；`RiskContext` 由持仓/统计模块
  实现，规则只读、无状态；风控规则在初始化阶段注册，`check` 为只读路径。

---

## 题 3：回报分发

### 对题目的理解

- 模块之间不能有任何关系（不继承公共基类），
- 新增 `ModuleD` 不能改 `Api`，
- 同一进程内。

本质是**观察者模式/发布订阅**：`Api` 只依赖分发器，模块只依赖订阅接口。

### 方案对比

1. `Api` 里保存 `ModuleA/B/C` 的指针列表并逐个调用：新增模块必须改 `Api`，
   且 `Api` 依赖所有具体模块，不满足要求。
2. 公共基类 `IModule` + 虚函数：所有模块继承同一个基类，违反“不能有任何关系”。
3. **类型安全的事件总线 `EventBus` + 订阅**：
   - 模块不继承任何东西，只需提供一个 `void onRtnOrder(const OrderRtn&)` 方法；
   - `Api` 只持有 `OrderRtnDispatcher&`，调用 `dispatch(rtn)`；
   - 新增 `ModuleD` 只需在初始化阶段 `dispatcher.subscribe(&moduleD, &ModuleD::onRtnOrder)`，
     `Api` 一行不改。
   - 实现文件：`src/p3_dispatch/dispatch.hpp`。
4. **显式观察者接口 + 命名适配器（不使用匿名 lambda，采用作为第二种实现）**：
   - 实现文件：`src/p3_dispatch/observer_dispatch.hpp`，命名空间
     `cpptest::dispatch::observer`，与 `EventBus` 并存、互不依赖；
   - `OrderRtnHandler`：分发器依赖的回调接口；
   - `ModuleOrderRtnHandler<Module>`：具名适配器，把 `Module* + 成员函数指针`
     包装成 `OrderRtnHandler`，模块本身不继承任何东西；
   - `OrderRtnHandlerList`：`add(module, &Module::onRtnOrder)` 注册、`remove(token)`
     退订、`dispatch(rtn)` 分发；`Api` 持有 `OrderRtnHandlerList&`；
   - 注册、退订、分发、回调里的增删都是显式的具名类型，没有 lambda 表达式，
     读调用链时不需要回看闭包捕获。

### 设计要点

- `EventBus` 按事件类型（`std::type_index`）分发，后续增加其它回报类型
  （成交回报等）不会影响已有订阅者。
- `publish` 时**先拷贝一份处理函数快照再调用**，不在持锁状态下回调，
  因此回调里 `subscribe`/`unsubscribe`/`publish` 都不会死锁。
- `unsubscribe` 用 token；同时通过 `shared_ptr<atomic<bool>>` 标记失效，
  防止已快照但尚未调用的回调在退订后继续执行。
- 观察者实现同样在锁内做快照、锁外回调，`remove` 按 token 删除；回调参数是
  `const OrderRtn&`，直接调用模块的 `onRtnOrder`。
- 两种实现都是同步分发（同进程内直接函数调用），无 IPC 开销。

---

## 题 4：回报触发

### 对题目的理解与坑

- 题目规定不能修改 `onMarketData` 和 `onRtnOrder`。
- `onMarketData` 持有 `m_Lock` 时调用 `sendOrderInternal`；
  `onRtnOrder` 进入时会对**同一把 `std::mutex`** 再次加锁。
  `std::mutex` 不可重入，因此 **`sendOrderInternal` 里直接调用 `onRtnOrder`
  必然死锁**。
- 内部报单没有外部回报线程，视为立即成交，需要自己触发回报；
  且内外报单的策略行为（状态维护、日志）必须完全一致。

### 方案对比

1. **直接调用 `onRtnOrder`**：死锁，不可行。
2. **把 `m_Lock` 换成 `std::recursive_mutex`**：题目中 `onMarketData` /
   `onRtnOrder` 的代码写死了 `std::unique_lock<std::mutex>`，换锁类型需要改这两个
   函数，违反“不能修改”。
3. **复制一份不加锁的回报处理逻辑**：内外两条路径容易分叉，难以保证行为一致，
   且以后加字段要改两处。
4. **内部回报入队 + 后台线程调用 `onRtnOrder`（采用）**：
   - `sendOrderInternal` 构造“立即全部成交”的 `OrderRtn`（`Filled`，
     `filledQty = qty`），放入队列；
   - 策略内部（`m_orderInternal == true` 时启动）一个工作线程，
     在 `onMarketData` 返回、`m_Lock` 释放后，从队列取出回报并调用
     `onRtnOrder`；
   - 内部、外部回报**最终都走同一个 `onRtnOrder`**，状态维护和日志天然只有一份，
     行为完全一致；无死锁、不修改给定函数。
   - 析构时停止线程前先把队列剩余回报处理完，避免丢回报。

### 设计要点

- 用 `std::condition_variable` + `std::deque<OrderRtn>` 做线程安全队列；
  工作线程在 `m_orderInternal` 为 `false` 时不启动，无额外线程开销。
- 工作线程调用 `onRtnOrder` 前会等待 `m_Lock` 释放，与外部回报线程的路径、
  加锁顺序完全一致，不会重入死锁。
- 内部报单与外部报单延迟差异：内部报单会毫秒级异步完成，
  属于“报完后自己触发回报”的实现方式。
- `m_orderInternal` 为 `const`，初始化后不可改，符合题意。
- 测试中：内部报单用条件变量等待回报，验证 `Filled` / `filledQty == qty`；
  外部报单验证 `onMarketData` 不产生回报、调用 `onRtnOrder` 后才更新，
  且两条路径都经过同一个 `onRtnOrder`。

---

## 题 5：多策略共享账户的 check-and-reserve 并发风控

### 对题目的理解

`Risk::check` 只看当前敞口、不占额度；多个策略并发报单时会出现 TOCTOU：
都看到旧敞口、都通过、合计超限。解决要点是把“校验”和“占用额度”放进同一个
临界区，并让预占额度有完整的生命周期（预占 → 成交/释放）。

### 设计

`ReservationRisk`（`src/p5_reservation/reservation_risk.hpp`、
`src/p5_reservation/reservation_risk.cpp`）：

- 每账户一个 `Account`，含自己的 `std::mutex`、限额、已用/已预占总量与按股票
  敞口、`id -> 预约` 表及自增 id。账户表本身用一把锁保护（只在首次创建/查找时用）。
- `tryReserve(order)`：同一 `Account::mutex` 内完成
  `已用 + 已预占 + 本次 <= 限额` 判断并登记预约，返回 `Reservation{token, accountId}`。
  同账户的并发报单串行化，因此不会超限；不同账户互不阻塞。
- 凭证 `token` 是随机生成的 64 位非零数（不是同账户顺序自增 id），
  同账户的其他调用方无法猜测伪造；凭证同时绑定 `accountId`，不能跨账户使用。
- `onFilled(reservation, notional)`：预约 → 已用（支持多次部分成交），
  金额超过预约剩余返回 false；预约用完即删除，重复调用返回 false。
- `release(reservation)`：释放剩余预约；重复释放返回 false。
- 未配置限额的账户额度上限默认为 `infinity`（默认放行）；`qty <= 0`、`price <= 0`
  或非有限值直接拒绝；浮点比较带 `1e-9` 容差。

### 并发正确性

- 所有对同一账户的读写都在该账户的锁内；跨账户无共享可变状态，空指针/已删除
  预约的边界访问都通过 `findAccount` + 账户锁检查。
- 凭证不可被猜测或跨账户使用：token 随机且绑定 accountId，只能操作对应账户自己的表；
  伪造/猜测的凭证返回 false，不影响任何额度；重复 `onFilled`/`release` 因预约已被删除而幂等失败。
- 测试：8 线程抢同一个 400 额度、每单 100，恰好 4 个成功；多线程交叉验证。

---

## 题 6：回报状态机 + 乱序/重复/撤单竞态

### 对题目的理解

回报链路会重复、乱序、出现撤单与成交竞态。需要：
按 `orderId` 维护状态，按 `seq` 保证按序应用，重复幂等，非法迁移不改变状态，
并对“撤单被拒”“撤单与成交竞态”给出明确优先级。

### 设计

`OrderTracker`（`src/p6_state/order_state.hpp`、
`src/p6_state/order_state.cpp`）：

- 每条回报带 `orderId` 和该订单内连续递增的 `seq`。
- `onReturn` 的结果用 `ProcessResult` 区分：
  `Applied` / `DuplicateIgnored` / `OutOfOrderBuffered` / `InvalidTransition` /
  `InvalidMessage`。
- **乱序**：`seq` 大于 `lastAppliedSeq + 1` 时缓存到 `std::map<seq, OrderRtn>`；
  后续缺失的 seq 到达后，用 `drain` 按序消费连续缓存的回报。
- **重复**：`seq <= lastAppliedSeq` 直接 `DuplicateIgnored`；同 seq 缓存也只保留
  第一份。
- **状态迁移表**（终态 = `Filled`/`Canceled`/`Rejected` 不可再迁移；
  所有迁移还要求 `filledQty` 单调不减、`filledQty <= qty`、`qty` 与首次回报一致）：

| 当前状态 \ 回报 status | New | PartiallyFilled | Filled | Canceled | Rejected | CancelRejected |
| --- | --- | --- | --- | --- | --- | --- |
| 未收到（首次） | → New | → PartiallyFilled | → Filled（清 cancelPending） | → Canceled（清 cancelPending） | → Rejected（清 cancelPending） | 非法 |
| New | Applied（状态不变） | → PartiallyFilled | → Filled（清 cancelPending） | → Canceled（清 cancelPending） | 非法 | 清 cancelPending，状态不变 |
| PartiallyFilled | 非法 | → PartiallyFilled（filledQty 单调） | → Filled（清 cancelPending） | → Canceled（保留 filledQty，清 cancelPending） | 非法 | 清 cancelPending，状态不变 |
| Filled / Canceled / Rejected | 非法 | 非法 | 非法 | 非法 | 非法 | 非法 |

- `requestCancel(orderId)` 在订单还没收到回报时也能先标记挂起（撤单先于回报到达），
  这个挂起标记会一直保留到首条 `New`/`PartiallyFilled` 之后的
  `Filled`/`Canceled`/`CancelRejected` 为止（首条 `New` 不会清除它）。
- `InvalidTransition` 不改状态，但**该 seq 仍被消费**（`lastAppliedSeq` 前进），
  后续 seq 继续按序处理，避免同一非法回报被反复重放。
- `forget(orderId)` 在订单终态且不再需要跟踪时回收状态与乱序缓存；
  `trackedOrderCount()` 可观测当前跟踪的订单数。不调用 `forget` 时记录会驻留内存，
  需由上层在订单终态后触发清理（或定期归档）。
- 全部操作由 `std::mutex` 保护，回报线程与撤单线程可并发调用。

### 测试覆盖

`src/tests/test_p5_p6.cpp::testProblem6()`：正常流转、重复、seq 2 先到的乱序、
3/2/1 多级补洞、撤单后 Filled 优先于 Canceled、部分成交后撤单、撤单被拒后继续成交、
成交量回退/超量/seq=0 非法报文、多线程乱序+重复并发投递。

---

## 题 7：L2 盘口重建（快照 + 增量 + 序号缺口）

### 设计要点

`OrderBook`（`src/p7_orderbook/order_book.hpp`、
`src/p7_orderbook/order_book.cpp`）：

- 内部用两个 `std::map`：买盘按价格降序、卖盘按价格升序，`begin()` 即最优价。
- `applySnapshot`：全量重建；先校验整份快照（合约非空且与当前盘口一致、
  `seq != 0`、所有价位有限且 > 0、买一价 < 卖一价无交叉），校验失败不破坏
  现有盘口；比 `lastSeq` 更旧的快照返回 `StaleSnapshot`（**与是否已同步无关**：
  缺口失同步后同样拒绝旧快照，避免 `lastSeq` 回退）。
- `applyDelta`：
  - 未收到快照（或缺口后等待新快照）→ `NoSnapshot`；
  - 合约与当前盘口不一致、`seq == 0`、价格非法 → `InvalidMessage`；
  - `seq <= lastSeq` → `DuplicateIgnored`（重复或快照已覆盖）；
  - `seq > lastSeq + 1` → `GapDetected` 并置 `synced = false`，等新快照重建；
  - `seq == lastSeq + 1` → 应用，`qty == 0` 删除价位。
- 失同步时对外不暴露旧盘口：`bestBid/bestAsk/midPrice` 返回 false，深度查询返回 0。
- 线程模型：单线程使用（行情线程内调用），类内不加锁；多线程访问由调用方加锁。

## 题 8：报单限流（令牌桶 + 多级规则）

### 设计要点

`OrderRateLimiter`（`src/p8_ratelimit/rate_limiter.hpp`、
`src/p8_ratelimit/rate_limiter.cpp`）：

- 规则 key 为 `(accountId, instrument)`：`accountId == 0` 为全局规则，空合约为该
  账户所有合约。一笔报单命中所有适用规则（全局、账户级、合约级可同时生效）。
- 令牌桶：容量 = `max(1, qps)`（`qps >= 1` 允许 qps 个突发；`0 < qps < 1` 时容量
  取 1，每 `1/qps` 秒补 1 个，避免“桶容量 < 1 导致永远发不出去”），按 `steady_clock`
  单调时间补令牌；`tryAcquire(order, now)` 两遍处理——先确认所有适用规则都有令牌，
  再统一消耗各 1 个，任一路径不足则一个都不消耗。第一遍复用的指针列表
  `m_scratch` 是成员变量，热路径无堆分配。
- 显式时间重载要求时间单调不减：若传入比上次更小的时间，按“未经过时间”处理且
  **不回拨** `lastRefill`，不会因时间回退多补令牌。
- `addRule` 对 `qps <= 0` 或非有限值（NaN/inf）都删除已有规则，避免 NaN 比较绕过限流；
  规则 key 的哈希使用 hash_combine 风格混合，减少碰撞。
- `canSend` 只校验不消耗（可带显式时间重载，便于测试与“预检后再由执行模块
  tryAcquire”的调用方式）。
- 内部加锁，多线程安全；并发抢 5 QPS 的 4×10 次恰好 5 次成功。
- 与题 5 的衔接：风控 `tryReserve` 通过后再 `tryAcquire` 限流；顺序反过来会浪费
  令牌，顺序正确时失败回滚(reservation) 即可。

## 题 9：有界队列与背压

### 设计要点

`BoundedQueue<T>`（`src/p9_queue/bounded_queue.hpp`）：

- 环形缓冲区 + 互斥量，容量固定；支持两种溢出策略：
  - `DropOldest`（默认）：满时覆盖最旧元素，保留最新——行情/回报关心最新状态；
  - `DropNewest`：满时拒绝新元素。
- 提供 `push/pop/peek/size/droppedCount/clear`；`droppedCount` 是累计监控指标，
  `clear()` 不清零。
- 环形缓冲不变量：`head` 指向最旧元素、`tail` 指向下一个写入位；`DropOldest`
  覆盖满队时 `tail == head`，覆盖后头尾一起前移，保证后续 push/pop 顺序正确。
- 对比：阻塞队列把背压传给生产者、无界队列有 OOM 风险；有界 + 丢弃策略两者
  兼顾。

## 题 10：慢消费者隔离的广播

### 设计要点

`BroadcastFanout<T>`（`src/p10_fanout/fanout.hpp`）：

- 每个订阅者一个独立的有界环形队列（容量固定，满丢最旧），`publish` 只做
  非阻塞入队，绝不等待任何消费者。
- 慢消费者只丢自己的旧数据，不影响其他订阅者与发布者；`droppedCount(id)`
  直接指出谁跟不上。
- `subscribe()` 返回 id，`unsubscribe(id)` 清空积压；所有访问由一把互斥量保护
  （或可升级为每 slot 独立锁 + shared_mutex，读多写少时更优）。
- 嵌套 `Ring` 的 `push` 负责溢出判断与覆盖（满时 `tail == head`，覆盖后头尾一起前移），
  并把丢弃次数累加到 slot 的 `droppedCount`；`publish` 不再重复统计。
- 退订后 slot 置 `active=false` 保留占位，id 不复用；订阅/退订通常只在初始化阶段
  发生（若需长期反复订阅，可改用空闲链表复用 slot 或 map 按 id 查找）。
- 测试：快订阅者每条都拿到；慢订阅者积压 4 条、丢 6 条、保留最新 4 条
  (7,8,9,10)；溢出后继续 publish/pop 顺序正确；退订后不再收到。
- **“任何一条都不能丢”的设计补充**：有界队列 + 丢弃从语义上保证不了不丢，需要改为：
  1. 持久化/可重放日志（如按订阅者写 WAL 或 ring file），消费者落后时从磁盘补读，
     溢出仅影响内存缓存而不丢数据；
  2. 流控/确认重传（ACK + 窗口/序号，订阅者未确认的数据保留在发送侧，超时重发），
     即长连接协议的做法；
  3. 若允许慢消费者反压则改为阻塞队列或独立线程 + 有界队列，但会牺牲“慢消费者不影响别人”
     的要求，需要按业务做隔离（如独立通道、批量拉取）。
  实际系统中通常是“行情快照类丢旧保新（本题做法）+ 关键回报/成交走可靠通道（ACK/重放）”
  两条路径分开。
