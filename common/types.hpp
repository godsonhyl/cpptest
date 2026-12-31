#pragma once

#include <cstdint>

namespace cpptest {

// ---------------------------------------------------------------------------
// Shared order / return types used by problems 2, 3 and 4.
// ---------------------------------------------------------------------------
struct Order {
    char instrumentId[20]{};  // 股票代码，如: 111111.SH, 222222.SH
    uint64_t accountId = 0;   // 报单账户（对应某个产品）
    double price = 0.0;       // 报单价格
    int32_t qty = 0;          // 报单数量
    // 其他字段...
    uint64_t orderId = 0;     // 报单号（用于回报关联）
};

enum class RtnStatus : std::uint8_t {
    New,
    PartiallyFilled,
    Filled,
    Canceled,
    Rejected,
    CancelRejected,  // 撤单被拒：订单仍有效，撤单挂起状态解除
};

// 订单回报
struct OrderRtn {
    char instrumentId[20]{};
    uint64_t accountId = 0;
    uint64_t orderId = 0;
    double price = 0.0;
    int32_t qty = 0;        // 委托数量
    int32_t filledQty = 0;  // 成交数量
    RtnStatus status = RtnStatus::New;
    uint64_t seq = 0;  // 该订单的回报序号（从 1 开始递增，用于乱序/去重）
};

// 策略用的简化行情
struct MarketData {
    char instrumentId[20]{};
    double lastPrice = 0.0;
    double bidPrice1 = 0.0;
    double askPrice1 = 0.0;
    // 其他字段...
};

}  // namespace cpptest
