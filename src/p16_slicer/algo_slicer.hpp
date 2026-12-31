#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace cpptest::slicer {

// ---------------------------------------------------------------------------
// 题目 16：算法拆单执行器（TWAP / VWAP）
//
// 背景：母单不能一次性砸向市场，需按时间或成交量分布拆成子单逐步执行。
// 执行器支持暂停、恢复、终止，并记录每片决策价、成交价与基准偏差，用于
// 滑点统计。
//
// 状态机：Pending → Slicing ⇄ Paused/Resumed → Completed / Aborted。
// 暂停后不再发新片，恢复后续发；终止后未发切片全部回收。
// 每片下发前仍需过风控（P5）与限流（P8），不通过则本片不下发并记录。
//
// 本实现给出 TWAP 均分切片；VWAP 按历史/实时成交量加权分配作为扩展点。
// ---------------------------------------------------------------------------

enum class AlgoType : std::uint8_t { TWAP, VWAP };

// 简化：Side 复用 P13 的口径，这里本地定义避免跨题依赖。
enum class Side : std::uint8_t { Buy, Sell };

enum class AlgoState : std::uint8_t {
    Pending,
    Slicing,
    Paused,
    Resumed,
    Completed,
    Aborted,
};

struct ParentOrder {
    std::uint64_t parentId = 0;
    std::string instrument;
    Side side = Side::Buy;
    std::int32_t totalQty = 0;
    double decisionPrice = 0.0;  // 信号生成时的决策价
    AlgoType algo = AlgoType::TWAP;
    int sliceCount = 1;
};

struct SlippageRecord {
    std::uint64_t parentId = 0;
    std::uint64_t childId = 0;
    double decisionPrice = 0.0;
    double avgFillPrice = 0.0;
    double benchmarkPrice = 0.0;
    double slippage = 0.0;
};

class AlgoSlicer {
public:
    // 注册母单并生成 TWAP 切片计划。
    void plan(const ParentOrder& parent) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_parent = parent;
        m_state = AlgoState::Pending;
        m_filledQty = 0;
        m_slices.clear();

        const int slices = parent.sliceCount > 0 ? parent.sliceCount : 1;
        const std::int32_t base = parent.totalQty / slices;
        std::int32_t remainder = parent.totalQty % slices;
        for (int i = 0; i < slices; ++i) {
            std::int32_t qty = base + (remainder-- > 0 ? 1 : 0);
            m_slices.push_back({qty, false});
        }
        m_nextSlice = 0;
    }

    void start() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state == AlgoState::Pending) m_state = AlgoState::Slicing;
    }

    void pause() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state == AlgoState::Slicing) m_state = AlgoState::Paused;
    }

    void resume() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state == AlgoState::Paused) m_state = AlgoState::Resumed;
    }

    void abort() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = AlgoState::Aborted;
    }

    // 取下一片待发数量；非 Slicing/Resumed 状态或已发完返回 0。
    std::int32_t nextSliceQty() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != AlgoState::Slicing && m_state != AlgoState::Resumed) {
            return 0;
        }
        while (m_nextSlice < static_cast<int>(m_slices.size())) {
            Slice& s = m_slices[m_nextSlice];
            ++m_nextSlice;
            if (!s.sent) {
                s.sent = true;
                return s.qty;
            }
        }
        return 0;
    }

    // 报告一片成交，累计成交并记录滑点；全部成交后置 Completed。
    void reportFill(std::uint64_t childId, std::int32_t qty,
                    double fillPrice, double benchmarkPrice) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_filledQty += qty;
        SlippageRecord rec;
        rec.parentId = m_parent.parentId;
        rec.childId = childId;
        rec.decisionPrice = m_parent.decisionPrice;
        rec.avgFillPrice = fillPrice;
        rec.benchmarkPrice = benchmarkPrice;
        rec.slippage = fillPrice - benchmarkPrice;
        m_records.push_back(rec);

        if (m_filledQty >= m_parent.totalQty) {
            m_state = AlgoState::Completed;
        }
    }

    AlgoState state() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_state;
    }

    std::int32_t filledQty() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_filledQty;
    }

    const std::vector<SlippageRecord>& slippageRecords() const {
        return m_records;  // 只读引用；调用方在无并发修改时读取
    }

private:
    struct Slice {
        std::int32_t qty;
        bool sent;
    };

    mutable std::mutex m_mutex;
    ParentOrder m_parent;
    AlgoState m_state = AlgoState::Pending;
    std::int32_t m_filledQty = 0;
    std::vector<Slice> m_slices;
    int m_nextSlice = 0;
    std::vector<SlippageRecord> m_records;
};

}  // namespace cpptest::slicer
