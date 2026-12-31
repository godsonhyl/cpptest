#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "common/types.hpp"

namespace cpptest::book {

// ---------------------------------------------------------------------------
// 题目 7：L2 盘口重建（快照 + 增量，序号缺口检测）
//
// 背景：L2 行情先给全量快照，再给逐笔增量；增量带连续递增的 seq。
// 链路丢包/乱序时会出现 seq 空洞；此时盘口不可信，必须标记失同步并等新快照。
//
// 规则：
//   - 收到快照前不能应用增量（NoSnapshot）；
//   - 快照/增量必须属于同一合约（instrument 非空且与当前盘口一致），否则 InvalidMessage；
//   - seq <= lastSeq 的增量是重复/快照已覆盖的旧增量，忽略（DuplicateIgnored）；
//   - seq == lastSeq + 1 才应用（Applied）；
//   - seq > lastSeq + 1 视为缺口：盘口失同步（GapDetected），需重新拉快照；
//   - 快照比当前盘口更旧（snapshot.seq < lastSeq，失同步后同样适用）拒绝（StaleSnapshot）；
//   - qty == 0 的增量表示删除该价位；
//   - 快照中出现买价 >= 卖价的交叉盘口视为非法（InvalidMessage）。
//
// 线程模型：单线程使用（通常只在行情线程内调用），本类不加锁；
// 若多线程访问需由调用方加锁。
// ---------------------------------------------------------------------------

struct PriceLevel {
    double price = 0.0;
    uint64_t qty = 0;
};

// 全量快照：seq 为该快照对应的最后一条增量序号。
struct BookSnapshot {
    std::string instrument;
    uint64_t seq = 0;
    std::vector<PriceLevel> bids;  // 买盘（内部按价格降序维护）
    std::vector<PriceLevel> asks;  // 卖盘（内部按价格升序维护）
};

// 增量：seq 为该笔更新的序号；qty == 0 表示删除该价位。
struct BookDelta {
    std::string instrument;
    uint64_t seq = 0;
    bool isBid = true;
    double price = 0.0;
    uint64_t qty = 0;
};

enum class BookUpdateResult : std::uint8_t {
    Applied,
    DuplicateIgnored,  // seq <= lastSeq：重复或快照已覆盖
    GapDetected,       // seq 不连续：盘口失同步，需要新快照
    NoSnapshot,        // 尚未收到快照（或缺口后等待新快照）
    StaleSnapshot,     // 快照序号比当前盘口更旧
    InvalidMessage,    // seq == 0、非法价格、合约不匹配、交叉盘口等
};

const char* bookUpdateResultName(BookUpdateResult result) noexcept;

class OrderBook {
public:
    OrderBook() = default;

    // 全量快照：重建盘口，之后才能应用增量。
    BookUpdateResult applySnapshot(const BookSnapshot& snapshot);

    // 增量更新：仅当 seq == lastSeq + 1 且盘口已同步时应用。
    BookUpdateResult applyDelta(const BookDelta& delta);

    bool synced() const noexcept { return m_synced; }
    uint64_t lastSeq() const noexcept { return m_lastSeq; }
    const std::string& instrument() const noexcept { return m_instrument; }

    // 最优价；盘口未同步或无对应档位时返回 false。
    bool bestBid(PriceLevel& out) const;
    bool bestAsk(PriceLevel& out) const;

    // 买一/卖一中间价（盘口同步且两边都有档位才返回 true）。
    bool midPrice(double& out) const;

    // 指定价位的数量；不存在或盘口未同步返回 0。
    uint64_t bidQty(double price) const;
    uint64_t askQty(double price) const;

    // 盘口深度（价位数）；盘口未同步时返回 0。
    std::size_t bidDepth() const noexcept { return m_synced ? m_bids.size() : 0; }
    std::size_t askDepth() const noexcept { return m_synced ? m_asks.size() : 0; }

private:
    std::map<double, uint64_t, std::greater<double>> m_bids;  // 价格降序
    std::map<double, uint64_t> m_asks;                        // 价格升序
    std::string m_instrument;    // 当前盘口所属合约（首次有效快照确定，之后不可更换）
    uint64_t m_lastSeq = 0;
    bool m_synced = false;
};

}  // namespace cpptest::book
