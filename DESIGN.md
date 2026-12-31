# 题目解答与设计说明

> 说明：当前 `README.md` 中只有 4 道题（1~4），没有第 5 题。以下对应 4 道题。

全部代码为 C++17，可编译、可运行、带自测。

## 构建与运行

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cpptest          # 四道题的演示输出
./build/cpptest_tests    # 自测（ctest 也会跑这个）
ctest --test-dir build --output-on-failure
```

代码位置：

| 题目 | 代码 |
| --- | --- |
| 1 行情处理 | `include/p1_quote/quote.hpp` |
| 2 风控设计 | `include/p2_risk/risk.hpp`、`src/p2_risk/risk.cpp` |
| 3 回报分发 | `include/p3_dispatch/dispatch.hpp` |
| 4 回报触发 | `include/p4_strategy/strategy.hpp` |
| 公共类型 | `include/common/types.hpp`、`include/common/utils.hpp` |
| 演示 / 自测 | `main.cpp`、`tests/test_all.cpp` |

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
   - 实现文件：`include/p3_dispatch/dispatch.hpp`。
4. **显式观察者接口 + 命名适配器（不使用匿名 lambda，采用作为第二种实现）**：
   - 实现文件：`include/p3_dispatch/observer_dispatch.hpp`，命名空间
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
