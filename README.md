# 全部题目一览

> 共 10 道题：每题包含背景、要求、考察点和参考实现位置；实现说明见 `DESIGN.md` 对应章节。
> 代码统一放在 `src/` 下，按题分目录：`src/p1_quote/`、`src/p2_risk/`、…、`src/p10_fanout/`，公共类型在 `src/common/`。

常考设计手法一览：

| 题目 | 场景 | 设计题眼 |
| --- | --- | --- |
| 1 不同券商行情处理 | 多券商行情结构差异 | 零拷贝适配、模板编译期分派、算法与券商解耦 |
| 2 风控设计 | 多产品差异化风控规则 | 规则接口、全局风控 vs 产品风控、可扩展性 |
| 3 回报分发 | 一收多发的进程内分发 | 观察者/发布订阅、模块零耦合、新增模块不改 Api |
| 4 回报触发 | 内部报单自行触发回报 | 锁不可重入、异步触发、内外路径一致 |
| 5 共享账户并发风控 | check-and-reserve | TOCTOU、按账户分锁、额度生命周期与幂等 |
| 6 回报状态机 | 乱序/重复/撤单竞态 | seq 补洞、状态迁移白名单、成交优先 |
| 7 L2 盘口重建 | 快照+增量+序号缺口 | 有序 map、失同步判定、快照新旧判定 |
| 8 报单限流 | QPS 令牌桶 | 多级规则合并、校验与消耗分离、单调时钟 |
| 9 有界队列背压 | 环形缓冲、慢消费者 | 覆盖最旧 vs 拒绝最新、丢弃计数监控 |
| 10 慢消费者隔离广播 | 一推多订阅者 | 每订阅者独立有界队列、背压隔离 |
| 11 无锁环形队列 | SPMC/MPMC 高并发队列 | 槽位序列号判空满、CAS 抢占、acquire/release 内存序 |
| 12 最新行情无锁读缓存 | 单写多读最新值 | 双缓冲/seqlock、写中途检测、旧对象回收 |
| 13 成交台账与持仓记账 | 成交幂等与持仓更新 | 成交唯一键去重、开平仓/T+1 可用额度、额度闭环 |
| 14 断连重连状态恢复 | 链路恢复与状态对齐 | 会话状态机、订单/盘口双路径恢复、序号对齐 |
| 15 滑动窗口统计风控 | 行为比率监控熔断 | 时间桶/时间堆、撤单率口径、多维聚合 |
| 16 算法拆单执行器 | TWAP/VWAP 拆单 | 调度状态机、切片分布、滑点基准口径 |
| 17 可靠投递 ACK 重传 | 关键消息不丢 | 序号窗口、ACK 释放、超时重传、接收幂等 |
| 18 盘口数据结构选型 | 价位容器选型论证 | 复杂度对比、负载建模、缓存友好性、失效条件 |

---

**以下测试题请使用c++实现，请提供：**
1. <ins>可编译</ins>的代码片段

    希望代码简洁逻辑清晰
2. 相应的文字描述

    需要能体现分析解决问题的思路和过程。内容可以包括：对题目的理解（如题目考察的重点是什么）；可能的方案有哪些，哪种比较好，原因是什么；解决方案的设计；等等

## 1. 不同券商行情处理

我们有个程序，需要部署到很多券商处。该程序其中一个模块在收到券商推送的股票行情时，需要利用行情计算该股票此时的中间价并打印出来，假设该函数名为`printMidPrice`。中间价 = (申卖价一+申买价一)/2。

每个券商行情数据结构不一样，但表达的意义是一样的，都包含某个股票某个时刻的买卖五档上的价格和数量。

譬如券商A给的行情数据结构为`MarketDataA`，定义为：
```c++
struct MarketDataA {
    char instrumentId[20];  //股票代码
    double askPrice1;       //申卖价一
    uint64_t askVolume1;    //申卖量一
    double bidPrice1;       //申买价一
    uint64_t bidVolume1;    //申买量一
    double askPrice2;       //申卖价二
    uint64_t askVolume2;    //申卖量二
    double bidPrice2;       //申买价二
    uint64_t bidVolume2;    //申买量二
    double askPrice3;       //申卖价三
    uint64_t askVolume3;    //申卖量三
    double bidPrice3;       //申买价三
    uint64_t bidVolume3;    //申买量三
    double askPrice4;       //申卖价四
    uint64_t askVolume4;    //申卖量四
    double bidPrice4;       //申买价四
    uint64_t bidVolume4;    //申买量四
    double askPrice5;       //申卖价五
    uint64_t askVolume5;    //申卖量五
    double bidPrice5;       //申买价五
    uint64_t bidVolume5;    //申买量五
    // 其余字段
    // .......
};
```
假设券商A通过`onQuoteA`回调函数通知我们收到新的行情，我们在里面调`printMidPrice`打印该股票的中间价：
```c++
void onQuoteA(const MarketDataA& quote)
{
    printMidPrice(XXX);
}
```

而券商B给的行情数据结构为`MarketDataB`，定义为：
```c++
struct MarketDataB {
    std::string code;       //股票代码
    double askPrice[5];     //申卖价
    uint64_t askVolume[5];  //申卖量
    double bidPrice[5];     //申买价
    uint64_t bidVolume[5];  //申买量
    // 其余字段
    // .......
};
```
假设券商B通过`onQuoteB`回调函数通知我们收到新的行情，我们在里面调`printMidPrice`打印该股票的中间价：
```c++
void onQuoteB(const MarketDataB& quote)
{
    printMidPrice(XXX);
}
```

请实现`printMidPrice`函数以及从A和B券商收到行情后的处理流程。要求：

- 算法需要封装在`printMidPrice`里，接入多家券商只需要**一个实现**，且不论接入多少券商，其内容无需修改。
- printMidPrice只能接受一个整体的数据结构作为参数。不能写成：
    ```c++
    void printMidPrice(const char *symbol, const double &bid1, const double &ask1)
    {
        cout << "symbol:" << symbol
            << ",mid price:" << (bid1 + ask1) / 2 << endl;
    }
    ```

- **不能**使用**额外的内存**来存放行情。比如定义一个中间的数据结构，`MyMarketData`，在所有券商行情回调里将行情拷贝到`MyMarketData`的对象里再调用`printMidPrice`。错误示例：

    ```c++
    struct MyMarketData {
        std::string code;
        double askPrice;       //申卖价一
        double bidPrice;       //申买价一
    };
    
    void printMidPrice(const MyMarketData& quote)
    {
        double midPrice;
        // 计算mid price
        midPrice = (quote.askPrice + quote.bidPrice) / 2;
        cout << "symbol:" << quote.code
            << ",mid price:" << midPrice << endl;
    }
    
    void onQuoteA(const MarketDataA& quote)
    {
        MyMarketData data; //不能使用额外的内存！！！
        data.code = quote.instrumentId;
        data.askPrice = quote.askPrice1;
        data.bidPrice = quote.bidPrice1;
        printMidPrice(data);
    }
    
    void onQuoteB(const MarketDataB& quote)
    {
        MyMarketData data; //不能使用额外的内存！！！
        data.code = quote.code;
        data.askPrice = quote.askPrice[0];
        data.bidPrice = quote.bidPrice[0];
        printMidPrice(data);
    }
    ```
- 可扩展性。如果有一个新的算法要用行情其他字段做计算，这个算法也可以只写一份放在库里。
- 性能越高越好。

## 2. 风控设计

有一套订单执行系统，它接收策略的报单信号，进行一系列处理，根据处理结果确定是拒绝报单还是把订单送到市场。

其中一个流程是风控（风险控制），如果报单满足风控要求，返回true，否则返回false。

风控模块需要满足不同产品的要求。假设有3个产品（A，B，C），产品A的要求是创业板股票市值不超过30%，每个股票市值占产品总市值比重不超过5%。产品B风控要求是不能持有创业板股票，撤单率不能大于50%。产品C的风控，每个股票市值占产品总市值比重不超过10%，不能交易商品期货。

假设每个产品对应一个账户，策略的报单信息在`Order`结构里，其中包含了账户信息：
```c++
struct Order
{
    char instrumentId[20];  //股票代码，如: 111111.SH, 222222.SH
    uint64_t accountId; //报单账户（对应某个产品）
    double price;       //报单价格
    int32_t qty;        //报单数量
    // 其他字段...
};
```


请设计一个风控系统满足上述要求。假设风控系统入口是`bool Risk::check(const Order& order)`。
请实现入口函数`Risk::check`的逻辑，以及Risk类的必要初始化操作。其他具体的风控的逻辑可以不实现，只需要写好接口以及注释。

该系统需要哪些类构成？各需要什么样的对外接口？
如何易于添加新的产品或新的风控需求？譬如，如果突然要求当前所有产品（A，B，C）都不能交易代码为`123456.SH`的股票，如何实现？请在代码里体现。


## 3. 回报分发

订单执行系统除了要处理报单，也要处理回报。

系统里一般有多个模块需要回报。譬如有的模块需要收回报，做一些统计用于风控。有的模块需要收回报，然后通过tcp连接发给策略。假设模块`class Api`负责和市场通信，`Api::onRtnOrder`回调函数从市场收回报并负责分发给内部各个模块。
```c++
// 从市场收到订单的回报
void Api::onRtnOrder(const OrderRtn& rtn)
{
    // 把回报发送给其他模块
}

```
假设有3个模块`class ModuleA`，`class ModuleB`和`class ModuleC`需要回报。请设计一个回报分发系统，在`class Api`收到市场里的订单回报后分发给其他模块。要求：

- `class ModuleA`，`class ModuleB`和`class ModuleC`等都是独立模块，不能有任何关系（譬如都继承自某一个公共类）。
- 需要考虑扩展性，譬如又有一个新的`class ModuleD`需要回报的情况下，不能修改`Api`模块的代码。
- 订单执行系统是一个**进程**。

## 4. 回报触发

有一个低频策略，其根据收到行情做一些计算，确定是否要报单。报单可能有两种行为：a) 报到内部系统，b) 报到外部（报给订单执行系统）。

报到内部系统还是外部，是初始化时确定的（通过参数），初始化后就不再改动。不管订单是报给内部还是外部，策略的行为要完全一样（包括内部状态维护和log打印）。

策略大致框架如下：

```c++
// 收到行情
void Strategy::onMarketData(const MarketData& md)
{
    std::unique_lock<std::mutex> lock(m_Lock);
    Order order;
    // 获取策略内部数据，并结合行情做一些计算
    // .......
    if (m_orderInternal)
    {
        sendOrderInternal(order);
    }
    else
    {
        sendOrderExternal(order);
    }
}

// 内部报单
void Strategy::sendOrderInternal(const Order& order)
{
    // 报到内部程序
    // ....

    /// 认为订单已成交，请完成回报触发逻辑。
}

// 外部报单
void Strategy::sendOrderExternal(const Order& order)
{
    // 报到外部程序
    // ....
}


// 回报，反馈订单的状态，如成交或撤单
void Strategy::onRtnOrder(const OrderRtn& rtn)
{
    std::unique_lock<std::mutex> lock(m_Lock);
    // 仓位更新，log打印，策略状态维护等
    // ....
}
```

如果是外部报单，有一个线程从订单执行系统收到回报后会调`Strategy::onRtnOrder`回调将订单的状态更新通知给策略。如果是内部报单，则没有这个逻辑。假如内部报单的话策略报出去后即可认为已经成交，为了维护策略内部状态正确，内部报单报完后需要自己触发回报。

请完成`Strategy::sendOrderInternal`的回报触发逻辑。要求：
- 不能修改`onMarketData`和`onRtnOrder`函数，可以给Strategy类添加必要的数据或函数。
- 可以借助标准库或任何第三方库。

---

## 5. 多策略共享账户的 check-and-reserve 并发风控

### 背景

一个产品（账户）可能同时运行多个策略实例，它们共用同一个账户额度。
现有风控入口是只读的：

```c++
bool Risk::check(const Order& order);   // 只校验，不占用额度
```

多个策略并发调用 `check` 时，各自看到的都是同一个旧状态，于是出现：

```
初始额度 100 万
线程1: check(60万) -> true
线程2: check(60万) -> true   // 也看到 100 万，于是通过
=> 两笔合计 120 万 > 100 万    (TOCTOU)
```

### 要求

1. 设计一个并发安全的风控模块，把**校验**和**额度预占**合并在一次原子操作中：
   - `tryReserve(const Order&)`：检查限额，通过则冻结本次报单的金额（价格×数量），
     返回预约凭证；不通过返回无效凭证。
   - 预约占用的额度在**成交确认**时转为已用（支持分笔部分成交），
     或在**拒单/撤单**时释放。
2. 同一账户的 `tryReserve` 必须原子，保证任意时刻“已用 + 已预占”不超限；
   不同账户之间不应互相阻塞。
3. 凭证必须幂等：重复 `onFilled`/`release` 或伪造凭证不能重复扣减额度。
4. 账户限额至少包括：账户总敞口上限、单只股票（合约）敞口上限；
   未配置限额的账户默认放行（无限额）。
5. 给出接口、关键实现与并发正确性说明。

### 考察点

- TOCTOU 与 check-and-reserve 原子性；
- 锁粒度（按账户分锁 vs 全局锁）、避免锁内做慢操作；
- 额度生命周期（预占→成交→释放）与幂等；
- 失败关闭、浮点误差。

### 参考实现位置

`src/p5_reservation/reservation_risk.hpp`、
`src/p5_reservation/reservation_risk.cpp`、
`src/tests/test_p5_p6.cpp::testProblem5()`。

---

## 6. 回报状态机 + 乱序 / 重复 / 撤单竞态

### 背景

订单回报从市场经多条链路到达订单执行系统，可能：

- **重复**：重发、重试导致同一条回报到达两次；
- **乱序**：撤单回报先于报单确认到达，或第 2 条比第 1 条先到；
- **撤单与成交竞态**：发出撤单请求后，先收到 `Filled`，随后又收到 `Canceled`；
- **非法迁移**：终态之后又来新回报、成交量回退等。

订单回报结构：

```c++
struct OrderRtn {
    uint64_t orderId;
    int32_t qty;          // 委托数量
    int32_t filledQty;    // 累计成交数量
    RtnStatus status;     // New / PartiallyFilled / Filled / Canceled / Rejected / CancelRejected
    uint64_t seq;         // 该订单内的回报序号，从 1 开始连续递增
};
```

### 要求

1. 实现 `OrderTracker`：
   - `ProcessResult onReturn(const OrderRtn& rtn);` —— 应用/去重/缓存乱序；
   - `void requestCancel(uint64_t orderId);` —— 标记撤单挂起；
   - `OrderStatus status(uint64_t orderId) const;` —— 查询当前状态。
2. 按 `seq` 保证**按序应用**、**重复幂等**：`seq` 小于等于已应用序号直接忽略；
   大于期望值先缓存，等空洞补齐后按序应用。
3. 状态迁移必须校验：
   - 终态（Filled / Canceled / Rejected）不可再迁移；
   - `filledQty` 单调不减且不超过 `qty`；
   - 撤单被拒（`CancelRejected`）解除撤单挂起但订单保持当前状态；
   - 撤单请求先于首条回报到达时，首条 `New` 不能清除撤单挂起；
   - 撤单与成交竞态时**成交优先**：已收到 `Filled` 后晚到的 `Canceled` 不改变状态；
   - 部分成交后撤单合法，保留已成交数量；撤单可在 `New` 或 `PartiallyFilled` 后发生。
4. 处理函数线程安全（回报线程与撤单线程可能并发调用）。
5. 给出状态迁移表和并发/乱序处理说明。

### 考察点

- 订单生命周期状态机与非法迁移；
- 用序号补洞处理乱序、幂等处理重复；
- 撤单/成交竞态的优先级；
- 并发安全与可观测性（`ProcessResult` 区分各类结果）。

### 参考实现位置

`src/p6_state/order_state.hpp`、`src/p6_state/order_state.cpp`、
`src/tests/test_p5_p6.cpp::testProblem6()`。

---

## 7. L2 盘口重建（快照 + 增量 + 序号缺口）

### 背景

L2 行情先给全量快照，再给逐笔增量；增量带连续递增的 `seq`。链路丢包/乱序会
出现序号空洞，此时盘口不可信，必须失同步并等待新快照重建。

```c++
struct PriceLevel { double price; uint64_t qty; };
struct BookSnapshot { std::string instrument; uint64_t seq; std::vector<PriceLevel> bids, asks; };
struct BookDelta { std::string instrument; uint64_t seq; bool isBid; double price; uint64_t qty; };
// qty == 0 表示删除该价位
```

### 要求

1. 实现 `OrderBook`：
   - `BookUpdateResult applySnapshot(const BookSnapshot&);`
   - `BookUpdateResult applyDelta(const BookDelta&);`
   - `bool bestBid(PriceLevel&) / bestAsk(PriceLevel&);`
   - `bool midPrice(double&);`、`bidQty(price) / askQty(price)`、`bidDepth()/askDepth()`
2. 规则：
   - 没收到快照前不能应用增量（`NoSnapshot`）；
   - `seq <= lastSeq` 是重复/旧增量，忽略（`DuplicateIgnored`）；
   - `seq == lastSeq + 1` 才应用（`Applied`）；
   - `seq > lastSeq + 1` 是缺口：盘口失同步（`GapDetected`），等待新快照；
   - 快照 `seq` 比当前盘口更旧拒绝（`StaleSnapshot`），非法快照不破坏现有盘口；
   - 失同步后对外不暴露旧盘口（最优价/中间价返回 false，深度为 0）。
   - 快照/增量必须属于同一合约、快照 `seq != 0`、买一 < 卖一（无交叉盘口），否则
     `InvalidMessage`；陈旧快照判定不依赖是否同步（缺口后同样拒绝旧快照）。
3. 说明如何组织数据结构使最优价/中间价查询为 O(1)~O(log n)。

### 考察点

状态同步与乱序处理、序号缺口、快照/增量语义、数据结构选择（有序 map）。

### 参考实现位置

`src/p7_orderbook/order_book.hpp`、`src/p7_orderbook/order_book.cpp`、
`src/tests/test_p7_p10.cpp::testProblem7()`。

---

## 8. 报单限流（交易所频率限制 + 令牌桶）

### 背景

交易所对账户/合约有独立的报单频率上限（QPS），超限会被拒单甚至处罚；
不能靠“收到拒绝再重试”。

### 要求

1. 实现 `OrderRateLimiter`：
   - `addRule({accountId, instrument, qps})`：`accountId == 0` 表示所有账户，
     空 `instrument` 表示所有合约；
   - `bool tryAcquire(const Order&, double nowSeconds);` —— 校验并消耗令牌；
   - `bool canSend(const Order&, double nowSeconds) const;` —— 只校验不消耗；
   - 使用单调时钟。
2. 一笔报单会命中所有适用规则（全局、账户级、合约级可同时生效），全部有令牌
   才允许发送；失败时一个令牌都不消耗。注意 `0 < qps < 1` 时桶容量按 1 计
   （每 `1/qps` 秒补 1 个令牌），时间回退不得多补令牌。
3. 支持显式传入时间（便于测试）；线程安全。
4. 与题 5 的 `tryReserve` 如何配合？说明顺序与失败回滚。

### 考察点

令牌桶、多级规则合并、校验与消耗分离、单调时钟、并发。

### 参考实现位置

`src/p8_ratelimit/rate_limiter.hpp`、`src/p8_ratelimit/rate_limiter.cpp`、
`src/tests/test_p7_p10.cpp::testProblem8()`。

---

## 9. 有界队列与背压

### 背景

行情/回报流量大、突发高。消费慢时不能无限堆积内存，也不能阻塞生产者
（一个慢模块不能拖垮整条链路）。

### 要求

1. 实现线程安全的有界环形队列 `BoundedQueue<T>`：
   - `bool push(const T&)`，`bool pop(T&)`，`peek`、`size`、`empty`、`clear`；
   - 两种溢出策略：`DropOldest`（满时覆盖最旧，保留最新）与 `DropNewest`
     （满时拒绝新元素）；
   - `droppedCount()` 统计背压导致的丢弃次数。
2. 对比阻塞队列、无界队列、丢弃最旧、丢弃最新四种策略的取舍。
3. 多线程生产者/慢消费者下队列大小始终不超过容量。

### 考察点

环形缓冲区、背压策略、监控指标、并发正确性。

### 参考实现位置

`src/p9_queue/bounded_queue.hpp`、
`src/tests/test_p7_p10.cpp::testProblem9()`。

---

## 10. 慢消费者隔离的行情广播

### 背景

一个行情线程要同时推给多个策略实例。有的策略快、有的慢；不能同步调用每个
订阅者，否则最慢的会拖慢行情线程和其他所有策略。

### 要求

1. 实现 `BroadcastFanout<T>`：
   - `subscribe()` 返回订阅者 id，`unsubscribe(id)`；
   - `publish(const T&)`：对每个活跃订阅者非阻塞入队（每个订阅者独立有界队列，
     满则丢该订阅者最旧）；
   - `bool pop(SubscriberId, T&)`：订阅者取自己的队列；
   - `backlog(id)`、`droppedCount(id)` 监控慢消费者。
2. 说明为什么“每订阅者独立有界队列 + 丢弃最旧”能让慢消费者不影响其他人。
3. 如果要求“任何一条都不能丢”，设计上还要加什么？

### 考察点

发布订阅的背压隔离、每订阅者队列、可观测性、语义取舍（最新值 vs 全量可靠）。

### 参考实现位置

`src/p10_fanout/fanout.hpp`、
`src/tests/test_p7_p10.cpp::testProblem10()`。

---

## 11–18 补充题目

第 11–18 题的背景、接口、硬性要求、考察点与参考实现位置见独立文件 [`PROBLEMS_P11_P18.md`](PROBLEMS_P11_P18.md)。与现有 1–10 题的衔接：11 对比 P9、12 衔接 P1/P7、13 闭环 P5、14 综合 P6/P7、15 对照 P8、16 衔接 P5/P8、17 落地 P10 追问、18 服务 P7。
