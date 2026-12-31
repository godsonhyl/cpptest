#include "reservation_risk.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <utility>

#include "common/utils.hpp"

namespace cpptest::reservation {

namespace {
// 浮点比较容差。
constexpr double kEps = 1e-9;

// 预约凭证 token 生成器：随机 64 位数（非 0），避免同账户内顺序 id 被猜测伪造。
uint64_t nextToken() {
    static std::mutex tokenMutex;
    static std::random_device rd;
    static std::mt19937_64 gen((static_cast<uint64_t>(rd()) << 32) ^ rd());
    uint64_t token = 0;
    std::lock_guard<std::mutex> lock(tokenMutex);
    do {
        token = gen();
    } while (token == 0);
    return token;
}
}  // namespace

// 每个账户独立的临界区：同账户的 check-and-reserve 原子，不同账户互不阻塞。
struct ReservationRisk::Account {
    struct ReservationEntry {
        std::string instrument;
        double remaining = 0.0;  // 尚未成交的预占额度
    };

    mutable std::mutex mutex;
    AccountLimits limits;
    double totalUsed = 0.0;
    double totalReserved = 0.0;
    std::unordered_map<std::string, double> usedByInstrument;
    std::unordered_map<std::string, double> reservedByInstrument;
    std::unordered_map<uint64_t, ReservationEntry> reservations;  // token -> 预约
};

namespace {

double lookup(const std::unordered_map<std::string, double>& map,
              const std::string& key) noexcept {
    const auto it = map.find(key);
    return it == map.end() ? 0.0 : it->second;
}

void subtract(std::unordered_map<std::string, double>& map, const std::string& key,
              double amount) {
    const auto it = map.find(key);
    if (it == map.end()) {
        return;
    }
    it->second -= amount;
    if (it->second <= kEps) {
        map.erase(it);
    }
}

}  // namespace

ReservationRisk::ReservationRisk() = default;
ReservationRisk::~ReservationRisk() = default;

void ReservationRisk::setLimits(uint64_t accountId, AccountLimits limits) {
    Account& account = accountFor(accountId);
    std::lock_guard<std::mutex> lock(account.mutex);
    account.limits = limits;
}

ReservationRisk::Account& ReservationRisk::accountFor(uint64_t accountId) {
    std::lock_guard<std::mutex> lock(m_accountsMutex);
    auto& slot = m_accounts[accountId];
    if (!slot) {
        slot = std::make_unique<Account>();
    }
    return *slot;
}

ReservationRisk::Account* ReservationRisk::findAccount(uint64_t accountId) {
    std::lock_guard<std::mutex> lock(m_accountsMutex);
    const auto it = m_accounts.find(accountId);
    return it == m_accounts.end() ? nullptr : it->second.get();
}

const ReservationRisk::Account* ReservationRisk::findAccount(uint64_t accountId) const {
    std::lock_guard<std::mutex> lock(m_accountsMutex);
    const auto it = m_accounts.find(accountId);
    return it == m_accounts.end() ? nullptr : it->second.get();
}

Reservation ReservationRisk::tryReserve(const Order& order) {
    if (order.qty <= 0 || !(order.price > 0.0) || !std::isfinite(order.price)) {
        return {};
    }
    const double notional =
        order.price * static_cast<double>(order.qty);
    if (!std::isfinite(notional)) {
        return {};
    }

    Account& account = accountFor(order.accountId);
    const std::string instrument(toView(order.instrumentId));

    std::lock_guard<std::mutex> lock(account.mutex);

    // check 与 reserve 在同一个锁内完成：并发报单不会各自看到旧敞口而超限。
    const double usedInst = lookup(account.usedByInstrument, instrument);
    const double reservedInst = lookup(account.reservedByInstrument, instrument);
    if (account.totalUsed + account.totalReserved + notional >
        account.limits.totalNotionalLimit + kEps) {
        return {};
    }
    if (usedInst + reservedInst + notional >
        account.limits.singleInstrumentNotionalLimit + kEps) {
        return {};
    }

    uint64_t token = nextToken();
    while (account.reservations.find(token) != account.reservations.end()) {
        token = nextToken();  // 极小概率冲突，重新生成
    }
    account.reservations.emplace(token, Account::ReservationEntry{instrument, notional});
    account.reservedByInstrument[instrument] += notional;
    account.totalReserved += notional;
    return Reservation{token, order.accountId};
}

bool ReservationRisk::onFilled(const Reservation& reservation, double filledNotional) {
    if (!reservation.valid() || !(filledNotional > 0.0) || !std::isfinite(filledNotional)) {
        return false;
    }
    Account* account = findAccount(reservation.accountId);
    if (account == nullptr) {
        return false;
    }

    std::lock_guard<std::mutex> lock(account->mutex);
    const auto it = account->reservations.find(reservation.token);
    if (it == account->reservations.end()) {
        return false;  // 凭证已用完/已释放/伪造
    }
    Account::ReservationEntry& entry = it->second;
    if (filledNotional > entry.remaining + kEps) {
        return false;  // 成交金额不能超过预占额度
    }

    const double applied = std::min(filledNotional, entry.remaining);
    entry.remaining -= applied;
    subtract(account->reservedByInstrument, entry.instrument, applied);
    account->totalReserved -= applied;
    account->usedByInstrument[entry.instrument] += applied;
    account->totalUsed += applied;

    if (entry.remaining <= kEps) {
        account->reservations.erase(it);
    }
    return true;
}

bool ReservationRisk::release(const Reservation& reservation) {
    if (!reservation.valid()) {
        return false;
    }
    Account* account = findAccount(reservation.accountId);
    if (account == nullptr) {
        return false;
    }

    std::lock_guard<std::mutex> lock(account->mutex);
    const auto it = account->reservations.find(reservation.token);
    if (it == account->reservations.end()) {
        return false;
    }
    const Account::ReservationEntry& entry = it->second;
    subtract(account->reservedByInstrument, entry.instrument, entry.remaining);
    account->totalReserved -= entry.remaining;
    account->reservations.erase(it);
    return true;
}

double ReservationRisk::usedNotional(uint64_t accountId, std::string_view instrumentId) const {
    const Account* account = findAccount(accountId);
    if (account == nullptr) {
        return 0.0;
    }
    std::lock_guard<std::mutex> lock(account->mutex);
    return lookup(account->usedByInstrument, std::string(instrumentId));
}

double ReservationRisk::reservedNotional(uint64_t accountId,
                                         std::string_view instrumentId) const {
    const Account* account = findAccount(accountId);
    if (account == nullptr) {
        return 0.0;
    }
    std::lock_guard<std::mutex> lock(account->mutex);
    return lookup(account->reservedByInstrument, std::string(instrumentId));
}

double ReservationRisk::totalUsedNotional(uint64_t accountId) const {
    const Account* account = findAccount(accountId);
    if (account == nullptr) {
        return 0.0;
    }
    std::lock_guard<std::mutex> lock(account->mutex);
    return account->totalUsed;
}

double ReservationRisk::totalReservedNotional(uint64_t accountId) const {
    const Account* account = findAccount(accountId);
    if (account == nullptr) {
        return 0.0;
    }
    std::lock_guard<std::mutex> lock(account->mutex);
    return account->totalReserved;
}

std::size_t ReservationRisk::pendingReservations(uint64_t accountId) const {
    const Account* account = findAccount(accountId);
    if (account == nullptr) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(account->mutex);
    return account->reservations.size();
}

}  // namespace cpptest::reservation
