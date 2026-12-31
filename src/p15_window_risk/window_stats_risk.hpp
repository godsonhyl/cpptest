#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cpptest::windowrisk {

// ---------------------------------------------------------------------------
// 题目 15：滑动窗口统计风控（撤单率 / 委托成交比）
//
// 背景：P8 令牌桶控制的是瞬时发送频率（QPS）；本题控制历史行为比率——
// 近 N 秒内撤单占委托比、报单/成交次数，超阈值熔断。统计口径与数据结构都
// 与 P8 不同。
//
// 实现：按 (accountId, instrument) 维护事件时间序列；record 时清理过期事件，
// 查询时汇总窗口内各类型计数。未配置阈值的维度默认不熔断。
//
// 统计口径：撤单率 = 撤单笔数 / 委托笔数（NewOrder）；分母为 0 时记 0。
// 部分成交后撤单仍计入撤单笔数。
//
// 与 P8 的边界：P8 事前拦截发送频率（令牌桶）；本题事后监控行为比率（滑动
// 窗口），超阈值后可触发熔断/告警。
//
// 并发：公开方法各自加锁；内部 xxxLocked 方法假定调用方已持锁，避免嵌套
// 加锁（std::mutex 不可重入）。
// ---------------------------------------------------------------------------

enum class EventType : std::uint8_t { NewOrder, Cancel, Fill, Reject };

struct OrderEvent {
    std::uint64_t accountId = 0;
    std::string instrument;  // 空串表示该账户所有合约
    EventType type = EventType::NewOrder;
    double nowSeconds = 0.0;  // 单调时钟秒
};

struct Counts {
    int newOrder = 0;
    int cancel = 0;
    int fill = 0;
    int reject = 0;
};

class WindowStatsRisk {
public:
    // 配置某维度的撤单率熔断阈值（0~1）。accountId == 0 表示全局，
    // instrument 为空表示该账户所有合约（规则层级与 P8 对齐）。
    void setCancelRatioLimit(std::uint64_t accountId, const std::string& inst,
                             double ratio) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_limits[Key{accountId, inst}] = ratio;
    }

    // 记录一条事件；清理早于 now - maxWindow 的过期事件。
    void record(const OrderEvent& ev, double maxWindowSec) {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto& events = m_events[Key{ev.accountId, ev.instrument}];
        prune(events, ev.nowSeconds - maxWindowSec);
        events.push_back({ev.type, ev.nowSeconds});
    }

    // 窗口内各类计数。
    Counts windowCounts(std::uint64_t accountId, const std::string& inst,
                        double windowSec, double now) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return countsLocked(accountId, inst, windowSec, now);
    }

    // 窗口内撤单率（0~1）。
    double cancelRatio(std::uint64_t accountId, const std::string& inst,
                       double windowSec, double now) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return ratioLocked(accountId, inst, windowSec, now);
    }

    // 是否触发该维度熔断；未配置阈值默认不熔断。
    bool isBreached(std::uint64_t accountId, const std::string& inst,
                    double windowSec, double now) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto lit = m_limits.find(Key{accountId, inst});
        if (lit == m_limits.end()) return false;
        return ratioLocked(accountId, inst, windowSec, now) > lit->second;
    }

private:
    struct Event {
        EventType type;
        double nowSeconds;
    };
    using Key = std::pair<std::uint64_t, std::string>;

    Counts countsLocked(std::uint64_t accountId, const std::string& inst,
                        double windowSec, double now) const {
        Counts c;
        const auto it = m_events.find(Key{accountId, inst});
        if (it == m_events.end()) return c;
        const double cutoff = now - windowSec;
        for (const Event& e : it->second) {
            if (e.nowSeconds < cutoff) continue;
            switch (e.type) {
                case EventType::NewOrder: ++c.newOrder; break;
                case EventType::Cancel:   ++c.cancel;  break;
                case EventType::Fill:     ++c.fill;    break;
                case EventType::Reject:   ++c.reject;  break;
            }
        }
        return c;
    }

    double ratioLocked(std::uint64_t accountId, const std::string& inst,
                       double windowSec, double now) const {
        const Counts c = countsLocked(accountId, inst, windowSec, now);
        if (c.newOrder == 0) return 0.0;
        return static_cast<double>(c.cancel) / c.newOrder;
    }

    static void prune(std::vector<Event>& events, double cutoff) {
        std::size_t keep = 0;
        while (keep < events.size() && events[keep].nowSeconds < cutoff) {
            ++keep;
        }
        if (keep > 0) {
            events.erase(events.begin(), events.begin() + keep);
        }
    }

    mutable std::mutex m_mutex;
    std::map<Key, std::vector<Event>> m_events;
    std::map<Key, double> m_limits;
};

}  // namespace cpptest::windowrisk
