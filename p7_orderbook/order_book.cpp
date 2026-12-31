#include "order_book.hpp"

#include <cmath>

namespace cpptest::book {

const char* bookUpdateResultName(BookUpdateResult result) noexcept {
    switch (result) {
        case BookUpdateResult::Applied: return "Applied";
        case BookUpdateResult::DuplicateIgnored: return "DuplicateIgnored";
        case BookUpdateResult::GapDetected: return "GapDetected";
        case BookUpdateResult::NoSnapshot: return "NoSnapshot";
        case BookUpdateResult::StaleSnapshot: return "StaleSnapshot";
        case BookUpdateResult::InvalidMessage: return "InvalidMessage";
    }
    return "Unknown";
}

BookUpdateResult OrderBook::applySnapshot(const BookSnapshot& snapshot) {
    // 先校验整份快照，校验失败时不破坏现有盘口。
    if (snapshot.instrument.empty()) {
        return BookUpdateResult::InvalidMessage;
    }
    if (!m_instrument.empty() && snapshot.instrument != m_instrument) {
        return BookUpdateResult::InvalidMessage;  // 不允许别的合约覆盖本盘口
    }
    if (snapshot.seq == 0) {
        return BookUpdateResult::InvalidMessage;
    }
    for (const PriceLevel& level : snapshot.bids) {
        if (!(level.price > 0.0) || !std::isfinite(level.price)) {
            return BookUpdateResult::InvalidMessage;
        }
    }
    for (const PriceLevel& level : snapshot.asks) {
        if (!(level.price > 0.0) || !std::isfinite(level.price)) {
            return BookUpdateResult::InvalidMessage;
        }
    }

    // 陈旧判定与是否同步无关：缺口后失同步时同样拒绝更旧的快照，避免 lastSeq 回退。
    if (snapshot.seq < m_lastSeq) {
        return BookUpdateResult::StaleSnapshot;
    }

    // 校验交叉盘口：买一价 >= 卖一价说明快照本身异常（或档位重复）。
    double bestBid = 0.0;
    double bestAsk = 0.0;
    for (const PriceLevel& level : snapshot.bids) {
        if (level.qty > 0 && level.price > bestBid) bestBid = level.price;
    }
    for (const PriceLevel& level : snapshot.asks) {
        if (level.qty > 0 && (bestAsk == 0.0 || level.price < bestAsk)) {
            bestAsk = level.price;
        }
    }
    if (bestBid > 0.0 && bestAsk > 0.0 && bestBid >= bestAsk) {
        return BookUpdateResult::InvalidMessage;
    }

    m_bids.clear();
    m_asks.clear();
    for (const PriceLevel& level : snapshot.bids) {
        if (level.qty > 0) {
            m_bids[level.price] = level.qty;
        }
    }
    for (const PriceLevel& level : snapshot.asks) {
        if (level.qty > 0) {
            m_asks[level.price] = level.qty;
        }
    }
    m_instrument = snapshot.instrument;
    m_lastSeq = snapshot.seq;
    m_synced = true;
    return BookUpdateResult::Applied;
}

BookUpdateResult OrderBook::applyDelta(const BookDelta& delta) {
    if (delta.seq == 0 || delta.instrument.empty() ||
        !(delta.price > 0.0) || !std::isfinite(delta.price)) {
        return BookUpdateResult::InvalidMessage;
    }
    if (!m_synced) {
        return BookUpdateResult::NoSnapshot;
    }
    if (delta.instrument != m_instrument) {
        return BookUpdateResult::InvalidMessage;  // 别的合约的增量不能改本盘口
    }
    if (delta.seq <= m_lastSeq) {
        return BookUpdateResult::DuplicateIgnored;
    }
    if (delta.seq != m_lastSeq + 1) {
        // 序号空洞：盘口不再可信，等待新快照重建。
        m_synced = false;
        return BookUpdateResult::GapDetected;
    }

    if (delta.isBid) {
        if (delta.qty == 0) {
            m_bids.erase(delta.price);
        } else {
            m_bids[delta.price] = delta.qty;
        }
    } else {
        if (delta.qty == 0) {
            m_asks.erase(delta.price);
        } else {
            m_asks[delta.price] = delta.qty;
        }
    }
    m_lastSeq = delta.seq;
    return BookUpdateResult::Applied;
}

bool OrderBook::bestBid(PriceLevel& out) const {
    if (!m_synced || m_bids.empty()) {
        return false;
    }
    out = PriceLevel{m_bids.begin()->first, m_bids.begin()->second};
    return true;
}

bool OrderBook::bestAsk(PriceLevel& out) const {
    if (!m_synced || m_asks.empty()) {
        return false;
    }
    out = PriceLevel{m_asks.begin()->first, m_asks.begin()->second};
    return true;
}

bool OrderBook::midPrice(double& out) const {
    if (!m_synced || m_bids.empty() || m_asks.empty()) {
        return false;
    }
    out = (m_bids.begin()->first + m_asks.begin()->first) * 0.5;
    return true;
}

uint64_t OrderBook::bidQty(double price) const {
    if (!m_synced) {
        return 0;
    }
    const auto it = m_bids.find(price);
    return it == m_bids.end() ? 0 : it->second;
}

uint64_t OrderBook::askQty(double price) const {
    if (!m_synced) {
        return 0;
    }
    const auto it = m_asks.find(price);
    return it == m_asks.end() ? 0 : it->second;
}

}  // namespace cpptest::book
