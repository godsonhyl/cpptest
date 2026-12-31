# 补充题目一览（P11 ~ P18）

> 沿用仓库现有 `README.md` 的出题格式：背景 → 结构体/接口 → 硬性要求 → 考察点 → 参考实现位置。
> 与 P1 ~ P10 的衔接在每题「定位」中标注；代码建议统一放在 `src/` 下，按题分目录，公共类型复用 `src/common/`。
> 全部代码为 C++17，可编译、可运行、带自测。

## 题目与现有题目的对照

| 题号 | 场景 | 设计题眼 | 衔接现有题 | 为什么优先出 |
| --- | --- | --- | --- | --- |
| 11 | 无锁环形队列（SPMC / MPMC） | 槽位序列号判别空满、CAS 抢占、内存序 | 对比 P9 带锁有界队列 | 低延迟岗必问，直接考无锁正确性与内存序，可与 P9 成对比题 |
| 12 | 最新行情无锁读缓存 | 双缓冲 / seqlock、写中途检测、对象回收 | 衔接 P1 行情接入、P7 盘口 | 单写多读经典场景，考读路径不阻塞写、不读到半更新值 |
| 13 | 成交台账与持仓记账 | 成交幂等、开平仓与可用额度、额度闭环 | 闭环 P5 预占额度 | 业务含量高，考一致性与幂等，与风控额度生命周期衔接 |
| 14 | 断连重连后的状态恢复 | 会话状态机、订单/盘口双路径恢复、序号对齐 | 综合 P6 状态机 + P7 盘口 | 容错综合题，区分度高，考察恢复时序与恢复期下单策略 |
| 15 | 滑动窗口统计风控 | 时间桶滑动窗口、行为比率口径、多维聚合 | 对照 P8 令牌桶限流 | 与瞬时频率限流区分，考统计口径与过期清理 |
| 16 | 算法拆单执行器（TWAP/VWAP） | 调度状态机、切片分布、滑点基准口径 | 衔接 P5 风控、P8 限流 | 贴合执行算法方向，考调度状态机与基准偏差记录 |
| 17 | 可靠投递（ACK + 重传） | 序号窗口、ACK 释放、超时重传、接收幂等 | 落地 P10「一条都不能丢」的追问 | 从「丢旧保新」反推可靠通道设计，考流控与持久化 |
| 18 | 盘口数据结构选型论证 | 复杂度对比、负载建模、缓存友好性、失效条件 | 服务于 P7 OrderBook | 纯设计论证题，不依赖完整业务代码，考复杂度分析与方案取舍 |

---

## 11. 无锁环形队列（SPMC / MPMC）

### 背景
P9 的 `BoundedQueue<T>` 用互斥量保护环形缓冲。在行情/报单热路径上，多线程争用同一把锁会成为瓶颈。本题要求实现一个**无锁（或细粒度）环形队列**，支持两种并发模型：

- **SPMC**：单生产者（行情线程写），多消费者（多个策略线程读）；
- **MPMC**：多生产者（多个策略线程并发报单入队），多消费者。

队列容量固定，不能无界堆积；溢出时先实现「拒绝最新」（`DropNewest`），「覆盖最旧」（`DropOldest`）作为扩展项。

### 接口与数据结构（建议）
```cpp
template <typename T>
class LockFreeRingQueue {
public:
    explicit LockFreeRingQueue(size_t capacity);  // 容量建议为 2 的幂

    bool push(const T& value);   // 生产者入队，满则返回 false
    bool pop(T& out);            // 消费者出队，空则返回 false

    size_t  approxSize() const;  // 无锁下仅为近似值，不要求精确
    uint64_t droppedCount() const;
};
```

每个槽位带一个原子**序列号**（sequence），用来判别该槽位是空、满还是被其他线程占用，避免单纯靠头尾指针造成的 ABA 问题。

### 要求
1. **SPMC**：生产者只有一个，`tail` 无需 CAS；消费者多线程竞争 `head`，需用 CAS 抢占出队槽位。
2. **MPMC**：`head`、`tail` 都通过 CAS 推进，CAS 失败重试；不允许两个线程拿到同一个槽位。
3. **可见性**：写槽位数据后再发布槽位状态（release 语义）；消费者看到槽位满后再读数据（acquire 语义）。不得用 relaxed 序发布数据，避免读者读到未完整写入的元素。
4. 容量固定；`push` 满、`pop` 空都不阻塞，直接返回 `false`。
5. `droppedCount` 用原子计数累计被拒绝的元素；`approxSize` 说明为什么无锁条件下给不出精确值。
6. 线程安全：析构时确保没有线程正在读写槽位；`T` 需满足可拷贝/可移动。
7. 对比 P9：说明无锁队列在争用程度、缓存行伪共享、实现复杂度上的取舍，什么场景下反而带锁队列更合适。

### 考察点
- 无锁环形缓冲的头尾原子指针与 CAS 抢占、失败重试；
- 槽位序列号判别空满、规避 ABA；
- acquire / release 内存序的作用，为什么数据发布不能用 relaxed；
- SPMC 与 MPMC 在头尾是否需要 CAS 上的差异；
- 近似大小、伪共享（false sharing）、对象回收边界；
- 与 P9 带锁队列的适用场景对比。

### 参考实现位置
`src/p11_lockfree_queue/lockfree_ring_queue.hpp`、
`src/tests/test_p11_p12.cpp::testProblem11()`。

---

## 12. 最新行情无锁读缓存（Latest Value Cache）

### 背景
一个行情线程持续写最新行情快照，多个策略线程只读最新值。要求：

- 读路径**不阻塞**写线程，写线程也不被读者阻塞；
- 读者要么拿到一份**完整**快照，要么拿到上一份，不能读到写到一半的中间态；
- 单写多读，不引入互斥量保护读路径。

### 接口与数据结构（建议）
```cpp
struct QuoteSnapshot {
    std::string instrument;
    double bidPrice1;  double askPrice1;
    uint64_t bidVolume1; uint64_t askVolume1;
    // 其余字段 ...
};

class LatestQuoteCache {
public:
    void publish(const QuoteSnapshot& snap);   // 写最新值（单写者）
    bool  latest(QuoteSnapshot& out) const;    // 读最新值（多读者）
};
```

### 要求
1. 给出并实现一种方案：
   - **seqlock**：写者先置序号为「写中」（奇），写完后置回（偶）；读者前后比对序号，不一致则重读；
   - **双缓冲**：持两份快照，写者更新非当前份后置换指针；读者通过 `atomic<shared_ptr<const QuoteSnapshot>>` 取当前份。
2. 两种方案分别说明适用场景：写很少读极多用哪种；写比较频繁、读者重读开销用哪种。
3. 明确为什么不能用「一个原子指针指向结构体，再逐字段更新」——读者会读到字段间不一致的快照。
4. 若快照内含堆对象，说明旧对象何时回收、如何保证读者仍持有时不被析构。
5. 极端情况下写者持续覆盖，读者可能反复重读：给出权衡（重读次数上限 / 退避）说明。

### 考察点
- 双缓冲与 seqlock 的选型、序号/版本号检测写中途；
- `atomic<shared_ptr>` 置换与对象生命周期回收；
- 内存序与可见性；
- 读多写少 vs 写频繁的方案取舍；
- 局部一致性（不可逐字段原子更新）。

### 参考实现位置
`src/p12_latest_cache/latest_quote_cache.hpp`、
`src/tests/test_p11_p12.cpp::testProblem12()`。

---

## 13. 成交台账与持仓记账

### 背景
成交回报到达后要更新账户持仓台账：开平仓、多空数量、可卖额度，并把 P5 中**预占的额度**在成交确认后转为已用、剩余释放。要求支持部分成交、重复成交幂等，并能对账。

### 接口与数据结构（建议）
```cpp
enum class Side : uint8_t { Buy, Sell };
enum class FillRejectReason : uint8_t {
    DuplicateFill, InvalidQty, OverSell, UnknownInstrument, InternalError
};

struct Fill {
    uint64_t    fillId;      // 成交唯一号，作为幂等键
    uint64_t    orderId;
    uint64_t    accountId;
    std::string instrument;
    Side        side;
    int32_t     filledQty;   // 本次成交数量（> 0）
    double      price;
};

struct Position {
    int32_t longQty;        // 总多头持仓
    int32_t shortQty;       // 总空头持仓
    int32_t availableLong;  // 可平多数量（受 T+1 等规则约束）
    double  avgCost;
};

class PositionBook {
public:
    // 应用一笔成交；重复 fillId 幂等忽略；非法成交不破坏现有台账
    FillRejectReason applyFill(const Fill& fill);

    bool  positionOf(uint64_t accountId, const std::string& instrument, Position& out) const;
    // 对账：导出成交流水 / 全部持仓
    std::vector<Fill>   fillsOf(uint64_t accountId) const;
    std::vector<Position> snapshot(uint64_t accountId) const;
};
```

### 要求
1. **幂等**：同一 `fillId` 重复到达直接忽略，不重复增减持仓；伪造/重复成交不能重复扣减可用额度。
2. **记账规则**：
   - 买入：多头持仓增加；按市场规则更新可卖额度（如 A 股当日买入不计入 `availableLong`，次日才可卖）；
   - 卖出：优先平多，扣减 `availableLong`；可用额度不足则拒绝（`OverSell`），不允许卖空（除非账户明确允许）；
   - 维护成交均价 `avgCost`。
3. **部分成交**：同一订单分多笔成交逐笔累加，台账始终反映累计结果。
4. **与 P5 闭环**：成交确认后把对应预约额度转为已用；成交不足预约的部分释放；接口预留与 `Reservation` 的衔接（不要求重复实现 P5 额度逻辑）。
5. **边界失败关闭**：`filledQty <= 0`、价格非法、超持仓平仓等拒绝并记录原因，现有持仓保持不变。
6. 回报线程可能并发调用，台账操作线程安全；成交流水可追溯、可对账。

### 考察点
- 成交唯一键幂等去重；
- 开平仓、多空、可用额度（T+1）记账一致性；
- 与额度预占生命周期的闭环（预占 → 成交 → 释放）；
- 并发安全与非法成交失败关闭；
- 流水留存与对账接口。

### 参考实现位置
`src/p13_position_book/position_book.hpp`、
`src/p13_position_book/position_book.cpp`、
`src/tests/test_p13.cpp::testProblem13()`。

---

## 14. 断连重连后的状态恢复

### 背景
订单执行系统与柜台/行情源之间的 TCP 连接可能断开重连。重连后必须恢复：订阅关系、在途订单跟踪、盘口与序号对齐。本题综合 P6（订单状态机）与 P7（盘口重建），考察恢复时序。

### 接口与状态（建议）
```cpp
enum class LinkState : uint8_t {
    Disconnected, Reconnecting, Subscribing, Syncing, Synced
};

class SessionRecovery {
public:
    void onLinkDown();                       // 链路断开
    void onReconnected();                    // 建连成功，开始恢复
    void onSnapshotApplied();                 // 盘口快照已重建
    bool  acceptNewOrder() const;            // 恢复完成前是否允许下新单
    LinkState state() const;
};
```

### 要求
1. **连接状态机**：`Disconnected → Reconnecting → Subscribing → Syncing → Synced`；任意阶段失败回到 `Reconnecting`，重连采用指数退避，避免雪崩。
2. **订单路径恢复**：
   - 重连后重新订阅/查询在途订单，与本地 `OrderTracker`（P6）状态对齐；
   - 长时间未确认回报的在途单要有超时处理（保留等待 / 主动撤销，策略需明确）；
   - 恢复期间到达的乱序/重复回报仍按 P6 规则处理。
3. **盘口路径恢复**：
   - 重连后拉取最新快照重建盘口，序号从快照 `seq` 继续；
   - 缺口期间旧盘口不可信，恢复完成前最优价/中间价不对外暴露（复用 P7 语义）；
   - 区分**可续传**（序号连续、补缺口即可）与**需全量重建**（快照重置）。
4. **恢复期间下单策略**：达到 `Synced` 前默认拒新单；撤单是否放行需明确并在代码中体现。
5. 每次断连、重连、恢复完成都留事件日志；暴露当前状态与最后恢复时间，便于排查。

### 考察点
- 会话恢复状态机与重连退避；
- 订单状态、盘口两条独立恢复路径；
- 序号 / 快照对齐，旧盘口不可信；
- 恢复期间的下单与撤单策略；
- 容错时序、可观测性。

### 参考实现位置
`src/p14_recovery/session_recovery.hpp`、
`src/p14_recovery/session_recovery.cpp`、
`src/tests/test_p14.cpp::testProblem14()`。

---

## 15. 滑动窗口统计风控（撤单率 / 委托成交比）

### 背景
P8 令牌桶控制的是**瞬时发送频率**（QPS）；本题控制的是**历史行为比率**：近 N 秒内撤单占委托比、报单次数、成交次数，超阈值则熔断。统计口径与数据结构都与 P8 不同。

### 接口与数据结构（建议）
```cpp
enum class EventType : uint8_t { NewOrder, Cancel, Fill, Reject };

struct OrderEvent {
    uint64_t    accountId;
    std::string instrument;   // 空串表示该账户所有合约
    EventType   type;
    double      nowSeconds;   // 单调时钟秒
};

class WindowStatsRisk {
public:
    void record(const OrderEvent& ev);

    int  orderCount(uint64_t account, const std::string& inst, double windowSec, double now) const;
    int  cancelCount(uint64_t account, const std::string& inst, double windowSec, double now) const;
    double cancelRatio(uint64_t account, const std::string& inst, double windowSec, double now) const;

    bool isBreached(uint64_t account, const std::string& inst, double now) const;
};
```

### 要求
1. **滑动窗口**：任选一种实现并说明取舍——
   - 环形时间桶：按固定粒度分桶，过期整桶淘汰；
   - 有序时间堆 / 队列：按时间戳淘汰最早事件；
   窗口内过期事件必须及时清理，不能只增不减。
2. **统计口径**：明确撤单率分母（委托笔数）与分子（撤单笔数）；部分成交后撤单如何计入，需在注释中写清。
3. **多维度聚合**：支持全局 / 账户级 / 合约级，规则层级与 P8 对齐；未配置阈值的维度默认不熔断。
4. 使用单调时钟；时间回退不得导致窗口误清或误判；多线程并发 `record` 线程安全。
5. 与 P8 对比：用途（行为比率 vs 发送频率）、数据结构（窗口统计 vs 令牌桶）、触发时机（事后监控 vs 事前拦截）分别说明。

### 考察点
- 滑动窗口实现（时间桶 / 时间堆）与过期清理；
- 行为比率统计口径；
- 全局 / 账户 / 合约多维聚合；
- 单调时钟与时间回退处理；
- 与 P8 限流的边界划分。

### 参考实现位置
`src/p15_window_risk/window_stats_risk.hpp`、
`src/p15_window_risk/window_stats_risk.cpp`、
`src/tests/test_p15.cpp::testProblem15()`。

---

## 16. 算法拆单执行器（TWAP / VWAP）

### 背景
母单（大单）不能一次性砸向市场，需要按时间或成交量分布拆成子单逐步执行。执行器要支持暂停、恢复、终止，并记录每片的决策价、成交价与基准偏差，用于滑点统计。

### 接口与数据结构（建议）
```cpp
enum class AlgoState : uint8_t {
    Pending, Slicing, Paused, Resumed, Completed, Aborted
};

struct ParentOrder {
    uint64_t    parentId;
    std::string instrument;
    Side        side;
    int32_t     totalQty;
    double      decisionPrice;   // 信号生成时的决策价
    AlgoType    algo;            // TWAP / VWAP
    int         sliceCount;      // TWAP 切片数
    double      startSec;
};

struct SlippageRecord {
    uint64_t parentId;
    uint64_t childId;
    double   decisionPrice;
    double   avgFillPrice;
    double   benchmarkPrice;  // 该片 TWAP / VWAP 基准
    double   slippage;
};
```

### 要求
1. **拆单分布**：
   - TWAP：总量均分到 N 个时间片，按间隔下发；
   - VWAP：按历史/实时成交量分布加权分配各片数量；
   - 每片下发前先过风控（P5）与限流（P8），不通过则本片不下发并记录。
2. **执行状态机**：`Pending → Slicing ⇄ Paused/Resumed → Completed/Aborted`；暂停后不再发新片，恢复后续发；终止后未发切片全部回收。
3. **部分成交与剩余重算**：子单部分成交后，剩余量在后续切片中重算；母单完成条件为累计成交 `totalQty`。
4. **滑点记录**：逐片记录决策价、成交均价、基准价与滑点；提供母单级别汇总（成交均价、相对基准的总偏差）。
5. 调度与报单链路并发；子单超时未成交要有处理策略（撤单 / 顺延）；执行器状态可查询、可观测。

### 考察点
- 调度状态机与母单生命周期；
- TWAP / VWAP 切片分布算法；
- 滑点基准口径（决策价 / 成交均价 / 基准价）；
- 部分成交、暂停、中止后的剩余量处理；
- 与风控、限流的串联顺序及并发安全。

### 参考实现位置
`src/p16_slicer/algo_slicer.hpp`、
`src/p16_slicer/algo_slicer.cpp`、
`src/tests/test_p16.cpp::testProblem16()`。

---

## 17. 可靠投递（ACK + 重传）

### 背景
P10 的广播采用「满则丢最旧」，适用于行情这种**最新值优先**的场景；但成交回报、订单回报等关键消息**一条都不能丢**。本题设计一条可靠通道：发送侧保留未确认消息，靠序号窗口 + ACK + 超时重传保证送达，接收侧幂等去重。

### 接口与数据结构（建议）
```cpp
struct ReliableMsg {
    uint64_t seq;
    std::string payload;
};

class ReliableSender {
public:
    void        send(const std::string& payload);      // 入发送窗口，分配 seq
    void        onAck(uint64_t ackSeq);                // 收到 ACK，释放窗口
    void        tick(double nowSec);                   // 超时检查，重传未确认消息
    size_t      windowSize() const;
};

class ReliableReceiver {
public:
    // 返回是否交付给上层；乱序缓存、重复幂等
    DeliverResult onMessage(const ReliableMsg& msg);
    uint64_t      nextExpectedSeq() const;
};
```

### 要求
1. **序号窗口**：发送侧维护已发送未确认窗口，窗口大小受限；`send` 分配单调递增 `seq`。
2. **ACK 释放**：支持累计 ACK（确认到 `ackSeq` 及之前）或选择性 ACK；被确认的消息从窗口移除。
3. **超时重传**：未在超时时间内收到 ACK 的消息重传；重传次数 / 上限需可配置。
4. **接收幂等**：重复消息按 `seq` 去重；乱序消息先缓存，空洞补齐后按序交付（复用 P6 的补洞思想）。
5. **持久化（可选）**：关键消息落 WAL / 日志，进程重启后窗口与未确认消息可恢复；说明持久化与性能的权衡。
6. **流控**：接收侧通过 ACK / 窗口反馈限制发送速度，防止发送侧压垮对端；明确可靠通道（回报/成交）与快通道（行情，丢旧保新）在系统中如何分流。

### 考察点
- 序号窗口与 ACK 语义（累计 / 选择性）；
- 超时重传、重传上限与去重幂等；
- 持久化与重连恢复；
- 接收侧流控与背压；
- 与 P10「丢旧保新」的语义边界。

### 参考实现位置
`src/p17_reliable/reliable_channel.hpp`、
`src/p17_reliable/reliable_channel.cpp`、
`src/tests/test_p17.cpp::testProblem17()`。

---

## 18. 盘口数据结构选型论证（纯设计题）

### 背景
P7 的 `OrderBook` 需要维护买卖各价位的价格与挂单量，支持：最优价查询、指定价位量查询、价位插入 / 删除 / 量更新、深度统计。本题**不要求实现完整撮合**，重点是为价位容器做选型论证：在不同真实负载下哪种数据结构更合适、各自的失效条件是什么。

### 需要对比的候选结构
- `std::map<Price, PriceLevel>`（红黑树，有序关联容器）；
- 有序扁平数组（价格排序的连续数组 + 二分查找）；
- 哈希表 + 辅助有序结构（查量 O(1)，最优价另维护有序索引）。

### 要求
1. **复杂度表**：给出各结构在以下操作上的平均 / 最坏复杂度——最优价（best bid/ask）、指定价位量查询、插入新价位、删除价位、价位量更新、全深度遍历。
2. **负载建模**：分别讨论三类真实负载下的表现——
   - 最优价附近高频挂单 / 撤单（热点贴近 best）；
   - 簿中段随机开新价位；
   - 深尾价位只读、极少变动。
3. **内存与缓存友好性**：指针追踪（树节点散布）vs 连续内存（数组缓存局部性）；数组插入引发的 `memmove` 成本；节点分配/回收开销。
4. **失效条件**：明确每种方案在什么负载下不再占优（例如扁平数组在中段频繁插入时 O(N) 搬移成为瓶颈）。
5. **结论与前提**：给出选型结论，并把结论绑定到明确的假设前提（挂撤分布、价位数量、更新频率）；不写「绝对最优」。
6. 结合 P7 接口（`bestBid/bestAsk`、`bidQty/askQty`、`bidDepth/askDepth`）列出典型操作序列，说明各结构在该序列下的实际开销。

### 考察点
- 各数据结构的插入 / 删除 / 查询 / 遍历复杂度分析；
- 负载假设驱动方案取舍，而非背复杂度表；
- 内存布局、缓存局部性与搬移成本；
- 方案失效条件与结论前提；
- 与真实盘口操作序列的对应。

### 参考实现位置
本题为论证题，可在 `src/p18_book_design/DESIGN_NOTES.md` 给出复杂度对比表与选型结论；不要求可编译撮合代码。
