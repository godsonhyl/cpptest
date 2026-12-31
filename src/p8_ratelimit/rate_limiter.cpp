#include "rate_limiter.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "common/utils.hpp"

namespace cpptest::rate {

namespace {

// 令牌桶容量：qps >= 1 时容量 = qps（允许 qps 个突发）；
// qps < 1 时容量至少为 1，否则永远凑不足 1 个令牌，报单会被永久拒绝。
double bucketCapacity(double qps) {
    return std::max(1.0, qps);
}

// 规则 key 是否适用于该报单：accountId == 0 为全局规则，空合约为全部合约。
bool ruleApplies(const std::string& ruleInstrument, uint64_t ruleAccountId,
                 std::string_view orderInstrument, uint64_t orderAccountId) {
    return (ruleAccountId == 0 || ruleAccountId == orderAccountId) &&
           (ruleInstrument.empty() || ruleInstrument == orderInstrument);
}

}  // namespace

std::size_t OrderRateLimiter::RuleKeyHash::operator()(const RuleKey& key) const noexcept {
    // 简单可靠的混合（Boost hash_combine 风格），比 XOR 更不易碰撞。
    std::size_t seed = std::hash<uint64_t>()(key.accountId);
    const std::size_t h = std::hash<std::string>()(key.instrument);
    seed ^= h + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    return seed;
}

void OrderRateLimiter::addRule(const RateLimitRule& rule) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const RuleKey key{rule.accountId, rule.instrument};
    // qps <= 0（不限制）或非有限值（NaN/inf，视为非法配置）都删除该规则。
    if (!std::isfinite(rule.qps) || rule.qps <= 0.0) {
        m_rules.erase(key);
        m_buckets.erase(key);
        return;
    }
    const bool isNewRule = m_rules.find(key) == m_rules.end();
    m_rules[key] = rule.qps;
    if (isNewRule) {
        // 新规则的桶未初始化，首次使用时从满令牌开始；
        // 覆盖已有规则时保留其当前桶状态（令牌与上次补满时间）。
    }
}

double OrderRateLimiter::refilledTokens(const Bucket& bucket, double qps, double now) {
    const double capacity = bucketCapacity(qps);
    if (!bucket.initialized) {
        return capacity;  // 首次使用：桶是满的
    }
    // 时间回退（now < lastRefill）时不补令牌，也不回退 lastRefill。
    const double elapsed = now > bucket.lastRefill ? now - bucket.lastRefill : 0.0;
    return std::min(capacity, bucket.tokens + elapsed * qps);
}

double OrderRateLimiter::steadyNowSeconds() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool OrderRateLimiter::canSend(const Order& order) const {
    return canSend(order, steadyNowSeconds());
}

bool OrderRateLimiter::canSend(const Order& order, double nowSeconds) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string_view instrument = toView(order.instrumentId);
    // 与 tryAcquire 相同的判定，但不修改任何桶状态。
    for (const auto& entry : m_rules) {
        const RuleKey& key = entry.first;
        if (!ruleApplies(key.instrument, key.accountId, instrument, order.accountId)) {
            continue;
        }
        const Bucket emptyBucket{};
        const auto it = m_buckets.find(key);
        const Bucket& bucket = it == m_buckets.end() ? emptyBucket : it->second;
        if (refilledTokens(bucket, entry.second, nowSeconds) < 1.0) {
            return false;
        }
    }
    return true;
}

bool OrderRateLimiter::tryAcquire(const Order& order, double nowSeconds) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string_view instrument = toView(order.instrumentId);

    // 第一遍：找出所有适用规则并确认令牌都足够，不足则一个都不消耗。
    // 复用成员 scratch（存指向 m_rules key 的指针，指向稳定且本锁内无增删）。
    m_scratch.clear();
    for (const auto& entry : m_rules) {
        const RuleKey& key = entry.first;
        if (!ruleApplies(key.instrument, key.accountId, instrument, order.accountId)) {
            continue;
        }
        const Bucket emptyBucket{};
        const auto it = m_buckets.find(key);
        const Bucket& bucket = it == m_buckets.end() ? emptyBucket : it->second;
        if (refilledTokens(bucket, entry.second, nowSeconds) < 1.0) {
            return false;
        }
        m_scratch.push_back(&key);
    }

    // 第二遍：统一消耗各 1 个令牌。
    for (const RuleKey* key : m_scratch) {
        const double qps = m_rules.at(*key);
        Bucket& bucket = m_buckets[*key];
        const double current = refilledTokens(bucket, qps, nowSeconds);
        bucket.tokens = current - 1.0;
        // 时间回退时不把 lastRefill 往回拨，避免之后在同一时刻重复补令牌。
        bucket.lastRefill =
            bucket.initialized && bucket.lastRefill > nowSeconds ? bucket.lastRefill : nowSeconds;
        bucket.initialized = true;
    }
    return true;
}

bool OrderRateLimiter::tryAcquire(const Order& order) {
    return tryAcquire(order, steadyNowSeconds());
}

void OrderRateLimiter::resetBuckets() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_buckets.clear();
}

}  // namespace cpptest::rate
