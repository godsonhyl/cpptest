#pragma once

#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace cpptest::position {

// ---------------------------------------------------------------------------
// 题目 13：成交台账与持仓记账
//
// 背景：成交回报到达后更新账户持仓台账：开平仓、多空数量、可卖额度，并把
// P5 中预占的额度在成交确认后转为已用、剩余释放。支持部分成交、重复成交
// 幂等，并可对账。
//
// 记账规则（简化为 A 股多头口径）：
//   - 买入：多头持仓增加；当日买入不计入可卖额度（T+1，次日才可卖）；
//   - 卖出：优先平多，扣减可卖额度；可卖额度不足则拒绝（OverSell）；
//   - 持仓成本按买入成交量加权平均；卖出不改变剩余持仓成本。
//
// 与 P5 的闭环：成交确认后由调用方把对应预约额度转为已用、剩余释放；
// 本类只负责台账与幂等，不重复实现额度预占逻辑。
// ---------------------------------------------------------------------------

enum class Side : std::uint8_t { Buy, Sell };

enum class FillRejectReason : std::uint8_t {
    Ok = 0,
    DuplicateFill,   // 同一 fillId 重复到达
    InvalidQty,      // 成交数量 <= 0
    InvalidPrice,    // 价格非法（非有限值）
    OverSell,        // 可卖额度不足，不允许卖空
};

struct Fill {
    std::uint64_t fillId = 0;
    std::uint64_t orderId = 0;
    std::uint64_t accountId = 0;
    std::string instrument;
    Side side = Side::Buy;
    std::int32_t filledQty = 0;
    double price = 0.0;
};

struct Position {
    std::int32_t longQty = 0;       // 总多头持仓
    std::int32_t availableLong = 0;  // 可平多数量（T+1 约束后）
    double avgCost = 0.0;
};

class PositionBook {
public:
    // 应用一笔成交；重复 fillId 幂等忽略；非法成交不破坏现有台账。
    FillRejectReason applyFill(const Fill& fill) {
        if (fill.filledQty <= 0) return FillRejectReason::InvalidQty;
        if (!std::isfinite(fill.price) || fill.price <= 0.0) {
            return FillRejectReason::InvalidPrice;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_fillIds.count(fill.fillId) != 0) {
            return FillRejectReason::DuplicateFill;
        }

        const Key key{fill.accountId, fill.instrument};
        Position& pos = m_positions[key];

        if (fill.side == Side::Buy) {
            const double oldCost = pos.avgCost * pos.longQty;
            pos.longQty += fill.filledQty;
            // T+1：当日买入不计入 availableLong，次日由结算/调用方解锁。
            pos.avgCost = (oldCost + fill.price * fill.filledQty) / pos.longQty;
        } else {
            if (fill.filledQty > pos.availableLong) {
                return FillRejectReason::OverSell;
            }
            pos.availableLong -= fill.filledQty;
            pos.longQty -= fill.filledQty;
            if (pos.longQty < 0) pos.longQty = 0;
            if (pos.longQty == 0) pos.avgCost = 0.0;
        }

        m_fillIds.insert(fill.fillId);
        m_fills.push_back(fill);
        return FillRejectReason::Ok;
    }

    // 结算解锁（T+1 次日）：把持仓中可卖额度放开。由结算/调用方在次日调用。
    void unlockAvailable(std::uint64_t accountId, const std::string& instrument,
                         std::int32_t qty) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (qty <= 0) return;
        Position& pos = m_positions[Key{accountId, instrument}];
        pos.availableLong += qty;
        if (pos.availableLong > pos.longQty) pos.availableLong = pos.longQty;
    }

    // 查询持仓；无记录返回 false。
    bool positionOf(std::uint64_t accountId, const std::string& instrument,
                    Position& out) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_positions.find(Key{accountId, instrument});
        if (it == m_positions.end()) return false;
        out = it->second;
        return true;
    }

    // 某账户的成交流水（对账用）。
    std::vector<Fill> fillsOf(std::uint64_t accountId) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<Fill> result;
        for (const Fill& f : m_fills) {
            if (f.accountId == accountId) result.push_back(f);
        }
        return result;
    }

    // 全部持仓快照（对账用）。
    std::vector<Position> snapshot(std::uint64_t accountId) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<Position> result;
        for (const auto& [key, pos] : m_positions) {
            if (key.first == accountId) result.push_back(pos);
        }
        return result;
    }

    // 已记账成交笔数（幂等键数量）。
    std::size_t recordedFillCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_fillIds.size();
    }

private:
    using Key = std::pair<std::uint64_t, std::string>;

    mutable std::mutex m_mutex;
    std::map<Key, Position> m_positions;
    std::unordered_set<std::uint64_t> m_fillIds;
    std::vector<Fill> m_fills;
};

}  // namespace cpptest::position
