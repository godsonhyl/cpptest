#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

#include "common/types.hpp"

namespace cpptest::rtn {

// ---------------------------------------------------------------------------
// 题目 6：回报状态机 + 乱序/重复/撤单竞态
//
// 同一笔订单的回报可能：
//   - 重复到达（交易所重发、链路重试）；
//   - 乱序到达（撤单回报先于报单确认回报）；
//   - 撤单与成交竞态（发出撤单后先收到 Filled，随后又收到 Canceled）；
//   - 非法迁移（已终态后仍有新回报）。
//
// 设计：
//   - 每条回报带 orderId + 该订单内单调递增的 seq；
//   - 按 orderId 维护状态、已应用的最大 seq，以及等待补洞的乱序缓存；
//   - 只有 seq == lastAppliedSeq + 1 才应用；更大 seq 先缓存，补洞后按序应用；
//     seq <= lastAppliedSeq 视为重复，直接忽略（幂等）；
//   - 状态迁移白名单校验：终态不可再变；filledQty 单调不减且不超过 qty；
//     撤单被拒（CancelRejected）解除撤单挂起但不改变订单状态；成交优先于撤单
//     （收到 Filled 后再晚到的 Canceled 被拒绝，不改状态）。
// ---------------------------------------------------------------------------

enum class OrderState : std::uint8_t {
    New,
    PartiallyFilled,
    Filled,
    Canceled,
    Rejected,
};

inline bool isTerminal(OrderState state) noexcept {
    return state == OrderState::Filled || state == OrderState::Canceled ||
           state == OrderState::Rejected;
}

const char* stateName(OrderState state) noexcept;

// 单条回报的处理结果。
enum class ProcessResult : std::uint8_t {
    Applied,            // 按序应用
    DuplicateIgnored,   // 重复回报，幂等忽略
    OutOfOrderBuffered, // 乱序，已缓存等待前面的 seq
    InvalidTransition,  // 非法状态迁移（不改状态；该 seq 仍被消费，后续 seq 继续处理）
    InvalidMessage,     // 报文本身非法（qty/filledQty/seq 非法等）
};

const char* processResultName(ProcessResult result) noexcept;

// 一笔订单的当前快照。
struct OrderStatus {
    bool known = false;           // 是否已收到过（并应用过）回报
    OrderState state = OrderState::New;
    int32_t qty = 0;
    int32_t filledQty = 0;
    uint64_t lastAppliedSeq = 0;  // 已连续应用的回报序号
    bool cancelPending = false;   // 已发撤单、等待回报
};

// 按订单维护状态机与乱序缓存；内部加锁，可被回报线程与撤单线程并发调用。
class OrderTracker {
public:
    // 收到一条订单回报，按序应用/去重/缓存乱序。
    ProcessResult onReturn(const OrderRtn& rtn);

    // 策略/执行模块发出撤单时调用：标记该订单撤单挂起。
    void requestCancel(uint64_t orderId);

    // 查询订单当前状态；未知订单返回 known == false 的默认快照。
    OrderStatus status(uint64_t orderId) const;

    // 已缓存等待补洞的乱序回报数量（监控用）。
    std::size_t bufferedCount(uint64_t orderId) const;

    // 订单已终态且不再需要跟踪时调用，回收该订单的状态与乱序缓存。
    // 调用方负责只在终态（或明确放弃该订单）后调用；返回 true 表示确实移除了记录。
    // 不调用时记录会一直保留（内存随订单数增长）。
    bool forget(uint64_t orderId);

    // 当前正在跟踪的订单数（含撤单占位、含终态未回收的订单）。
    std::size_t trackedOrderCount() const;

private:
    struct TrackedOrder {
        OrderStatus status;
        std::map<uint64_t, OrderRtn> buffered;  // seq -> 等待前面空洞的回报
    };

    // 应用一条“正好是下一条”的回报。返回 false 表示非法迁移（状态不变）。
    static bool apply(TrackedOrder& order, const OrderRtn& rtn);

    // 校验并消费连续的 seq；返回追加处理中是否出现非法迁移。
    bool drain(TrackedOrder& order);

    mutable std::mutex m_mutex;
    std::unordered_map<uint64_t, TrackedOrder> m_orders;
};

}  // namespace cpptest::rtn
