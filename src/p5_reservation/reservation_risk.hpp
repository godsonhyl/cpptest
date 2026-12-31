#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "common/types.hpp"

namespace cpptest::reservation {

// ---------------------------------------------------------------------------
// 题目 5：多策略共享账户的 check-and-reserve 并发风控
//
// 背景：同一个产品（账户）可能同时运行多个策略实例。`Risk::check` 只是只读
// 判断，并发报单时各自都通过、合计却超限（TOCTOU）。
//
// 方案：把“检查”和“预占额度”放在同一临界区内原子完成：
//   tryReserve(order)   —— 校验限额并冻结本次报单金额，返回预约凭证；
//   onFilled(凭证, 金额) —— 成交确认：预约转为已用（支持多次部分成交）；
//   release(凭证)       —— 拒单/撤单/失败：释放剩余预约。
//
// 并发策略：按账户分锁（每个 Account 一把互斥量），
//   - 同一账户的 check + reserve 原子（不会超限）；
//   - 不同账户互不阻塞；
//   - 凭证操作以账户内自增 id 定位，重复 release/onFilled 不会重复扣减。
// ---------------------------------------------------------------------------

// 账户级别限额。默认无限额（未显式配置的产品默认放行）。
struct AccountLimits {
    double totalNotionalLimit = std::numeric_limits<double>::infinity();
    // 单只股票（合约）敞口上限。
    double singleInstrumentNotionalLimit = std::numeric_limits<double>::infinity();
};

// tryReserve 返回的预约凭证；token == 0 表示预约失败/无效。
// token 由随机数生成（非同账户顺序自增），无法被同账户的其他调用方猜测伪造。
struct Reservation {
    uint64_t token = 0;
    uint64_t accountId = 0;

    bool valid() const noexcept { return token != 0; }
};

class ReservationRisk {
public:
    ReservationRisk();
    ~ReservationRisk();
    ReservationRisk(const ReservationRisk&) = delete;
    ReservationRisk& operator=(const ReservationRisk&) = delete;

    // 设置账户限额；未调用过的账户使用无限额默认值。
    void setLimits(uint64_t accountId, AccountLimits limits);

    // 原子 check-and-reserve：校验
    //   已用总敞口 + 已预占总敞口 + 本次金额 <= 总限额
    //   该股票已用 + 已预占 + 本次金额       <= 单票限额
    // 通过则冻结本次金额并返回凭证；否则返回无效凭证。
    Reservation tryReserve(const Order& order);

    // 成交确认：把预约中的 filledNotional 转为已用额度（可多次调用模拟部分成交）。
    // 凭证不存在（已释放/已用完/伪造）时返回 false。
    bool onFilled(const Reservation& reservation, double filledNotional);

    // 释放该预约剩余的全部额度（拒单/撤单/失败）；凭证不存在返回 false。
    bool release(const Reservation& reservation);

    // 以下为监控/测试用只读快照。
    double usedNotional(uint64_t accountId, std::string_view instrumentId) const;
    double reservedNotional(uint64_t accountId, std::string_view instrumentId) const;
    double totalUsedNotional(uint64_t accountId) const;
    double totalReservedNotional(uint64_t accountId) const;
    std::size_t pendingReservations(uint64_t accountId) const;

private:
    struct Account;
    Account& accountFor(uint64_t accountId);
    Account* findAccount(uint64_t accountId);
    const Account* findAccount(uint64_t accountId) const;

    mutable std::mutex m_accountsMutex;
    std::unordered_map<uint64_t, std::unique_ptr<Account>> m_accounts;
};

}  // namespace cpptest::reservation
