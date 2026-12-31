#include "order_state.hpp"

#include <utility>

namespace cpptest::rtn {

const char* stateName(OrderState state) noexcept {
    switch (state) {
        case OrderState::New: return "New";
        case OrderState::PartiallyFilled: return "PartiallyFilled";
        case OrderState::Filled: return "Filled";
        case OrderState::Canceled: return "Canceled";
        case OrderState::Rejected: return "Rejected";
    }
    return "Unknown";
}

const char* processResultName(ProcessResult result) noexcept {
    switch (result) {
        case ProcessResult::Applied: return "Applied";
        case ProcessResult::DuplicateIgnored: return "DuplicateIgnored";
        case ProcessResult::OutOfOrderBuffered: return "OutOfOrderBuffered";
        case ProcessResult::InvalidTransition: return "InvalidTransition";
        case ProcessResult::InvalidMessage: return "InvalidMessage";
    }
    return "Unknown";
}

bool OrderTracker::apply(TrackedOrder& order, const OrderRtn& rtn) {
    OrderStatus& st = order.status;

    // 首次收到该订单的回报：直接进入对应状态。
    // 注意：不在这里清除 cancelPending —— 撤单请求可能先于首条回报到达
    // （requestCancel 已建占位并把 cancelPending 置 true），必须保留到
    // 真正收到 CancelRejected/Canceled/Filled 时才清除。
    if (!st.known) {
        switch (rtn.status) {
            case RtnStatus::New:
                st.state = OrderState::New;
                break;
            case RtnStatus::PartiallyFilled:
                st.state = OrderState::PartiallyFilled;
                break;
            case RtnStatus::Filled:
                st.state = OrderState::Filled;
                st.cancelPending = false;  // 成交优先于撤单
                break;
            case RtnStatus::Canceled:
                st.state = OrderState::Canceled;
                st.cancelPending = false;
                break;
            case RtnStatus::Rejected:
                st.state = OrderState::Rejected;
                st.cancelPending = false;
                break;
            case RtnStatus::CancelRejected:
                return false;  // 没有订单就收到“撤单被拒”不合法
        }
        st.known = true;
        st.qty = rtn.qty;
        st.filledQty = rtn.filledQty;
        return true;
    }

    // 终态之后不允许任何进一步迁移（重复由 seq 去重处理）。
    if (isTerminal(st.state)) {
        return false;
    }

    // 成交量必须单调不减。
    if (rtn.filledQty < st.filledQty) {
        return false;
    }
    // 委托数量在订单生命周期内必须保持不变（首次回报确定后不允许变化）。
    if (rtn.qty != st.qty) {
        return false;
    }

    OrderState next = st.state;
    switch (rtn.status) {
        case RtnStatus::New:
            // 非首次的 New 视为重复确认，状态不变。
            if (st.state != OrderState::New) {
                return false;
            }
            break;
        case RtnStatus::PartiallyFilled:
            // New 或 PartiallyFilled 都可以继续部分成交。
            next = OrderState::PartiallyFilled;
            break;
        case RtnStatus::Filled:
            // 成交优先于撤单：即使 cancelPending，收到 Filled 也进入终态。
            next = OrderState::Filled;
            st.cancelPending = false;
            break;
        case RtnStatus::Canceled:
            // 部分成交后撤单是合法的，保留已成交数量。
            next = OrderState::Canceled;
            st.cancelPending = false;
            break;
        case RtnStatus::Rejected:
            // 已确认（New）后不会再有 Rejected（撮合前拒单只应出现在首条）。
            return false;
        case RtnStatus::CancelRejected:
            // 撤单被拒：订单仍有效，解除撤单挂起，状态保持不变。
            st.cancelPending = false;
            break;
    }

    st.state = next;
    st.qty = rtn.qty;
    st.filledQty = rtn.filledQty;
    return true;
}

bool OrderTracker::drain(TrackedOrder& order) {
    bool ok = true;
    while (true) {
        const uint64_t nextSeq = order.status.lastAppliedSeq + 1;
        const auto it = order.buffered.find(nextSeq);
        if (it == order.buffered.end()) {
            break;
        }
        const OrderRtn rtn = it->second;
        order.buffered.erase(it);
        order.status.lastAppliedSeq = nextSeq;
        if (!apply(order, rtn)) {
            ok = false;  // 该 seq 已消费，但不改状态；继续尝试后面的
        }
    }
    return ok;
}

ProcessResult OrderTracker::onReturn(const OrderRtn& rtn) {
    if (rtn.seq == 0) {
        return ProcessResult::InvalidMessage;  // 必须携带每单连续序号
    }
    if (rtn.qty < 0 || rtn.filledQty < 0 || rtn.filledQty > rtn.qty) {
        return ProcessResult::InvalidMessage;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    TrackedOrder& order = m_orders[rtn.orderId];
    OrderStatus& st = order.status;

    if (rtn.seq <= st.lastAppliedSeq) {
        return ProcessResult::DuplicateIgnored;  // 重复或已过期的旧回报
    }

    const uint64_t expected = st.lastAppliedSeq + 1;
    if (rtn.seq > expected) {
        // 前面还有空洞：缓存，等前面的 seq 到达后按序应用。
        order.buffered.emplace(rtn.seq, rtn);  // 同 seq 重复只保留第一份
        return ProcessResult::OutOfOrderBuffered;
    }

    // seq 正好是下一条：应用它，再尝试消费缓存中连续的后续回报。
    st.lastAppliedSeq = rtn.seq;
    if (!apply(order, rtn)) {
        drain(order);  // 即使这条非法，后面的连续回报仍应尝试
        return ProcessResult::InvalidTransition;
    }
    const bool drainedOk = drain(order);
    return drainedOk ? ProcessResult::Applied : ProcessResult::InvalidTransition;
}

void OrderTracker::requestCancel(uint64_t orderId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_orders.find(orderId);
    if (it == m_orders.end()) {
        // 撤单可能先于回报到达：先建占位，后续回报仍按 seq 正常应用。
        TrackedOrder& order = m_orders[orderId];
        order.status.cancelPending = true;
        return;
    }
    if (!isTerminal(it->second.status.state)) {
        it->second.status.cancelPending = true;
    }
}

OrderStatus OrderTracker::status(uint64_t orderId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_orders.find(orderId);
    if (it == m_orders.end()) {
        return OrderStatus{};
    }
    return it->second.status;
}

std::size_t OrderTracker::bufferedCount(uint64_t orderId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_orders.find(orderId);
    return it == m_orders.end() ? 0 : it->second.buffered.size();
}

bool OrderTracker::forget(uint64_t orderId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_orders.find(orderId);
    if (it == m_orders.end()) {
        return false;
    }
    m_orders.erase(it);
    return true;
}

std::size_t OrderTracker::trackedOrderCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_orders.size();
}

}  // namespace cpptest::rtn
