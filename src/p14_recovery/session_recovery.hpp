#pragma once

#include <cstdint>
#include <mutex>

namespace cpptest::recovery {

// ---------------------------------------------------------------------------
// 题目 14：断连重连后的状态恢复
//
// 背景：与柜台/行情源的 TCP 连接可能断开重连。重连后必须恢复订阅关系、
// 在途订单跟踪，并重新对齐盘口与序号。本题综合 P6（订单状态机）与 P7
// （盘口重建），考察恢复时序。
//
// 恢复状态机：
//   Disconnected → Reconnecting → Subscribing → Syncing → Synced
//     任意阶段失败 → Reconnecting（指数退避重连，由调用方调度）。
//
// 两条恢复路径：
//   - 订单路径：重连后重新订阅/查询在途订单，与本地 OrderTracker 对齐；
//     长时间未确认回报的在途单由调用方按超时策略保留等待或主动撤销。
//   - 盘口路径：拉取最新快照重建盘口，序号从快照 seq 继续；缺口期间旧盘口
//     不可信，恢复完成前最优价/中间价不对外暴露（复用 P7 语义）。
//
// 恢复策略：达到 Synced 前默认拒新单；撤单是否放行由调用方按业务决定。
// ---------------------------------------------------------------------------

enum class LinkState : std::uint8_t {
    Disconnected,
    Reconnecting,
    Subscribing,
    Syncing,
    Synced,
};

class SessionRecovery {
public:
    // 链路断开。
    void onLinkDown() {
        std::lock_guard<std::mutex> lock(m_mutex);
        setState(LinkState::Disconnected);
    }

    // 建连成功，开始重连与重订阅。
    void onReconnected() {
        std::lock_guard<std::mutex> lock(m_mutex);
        setState(LinkState::Reconnecting);
        setState(LinkState::Subscribing);
    }

    // 订阅关系已恢复，开始等待盘口/快照对齐。
    void onSubscribed() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state == LinkState::Subscribing) {
            setState(LinkState::Syncing);
        }
    }

    // 盘口快照已重建、序号已对齐，恢复完成。
    void onSnapshotApplied() {
        std::lock_guard<std::mutex> lock(m_mutex);
        setState(LinkState::Synced);
    }

    // 任意阶段失败：回到 Reconnecting 等待退避后重连。
    void onRecoveryFailed() {
        std::lock_guard<std::mutex> lock(m_mutex);
        setState(LinkState::Reconnecting);
    }

    // 恢复完成前是否允许下新单：仅 Synced 放行。
    bool acceptNewOrder() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_state == LinkState::Synced;
    }

    LinkState state() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_state;
    }

    // 状态变更次数（可观测，辅助排查反复重连）。
    std::uint64_t stateChangeCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_stateChanges;
    }

private:
    void setState(LinkState s) {
        if (m_state != s) {
            m_state = s;
            ++m_stateChanges;
        }
    }

    mutable std::mutex m_mutex;
    LinkState m_state = LinkState::Disconnected;
    std::uint64_t m_stateChanges = 0;
};

}  // namespace cpptest::recovery
