#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/types.hpp"

namespace cpptest::rate {

// ---------------------------------------------------------------------------
// 题目 8：报单限流（交易所频率限制 + 令牌桶）
//
// 背景：交易所对账户/合约有独立的报单频率上限（QPS），超限会被拒绝甚至处罚，
// 不能靠“收到拒绝再重试”。
//
// 设计：
//   - 规则按 (accountId, instrument) 配置，统一用令牌桶实现：
//       accountId == 0  表示对所有账户生效（所有账户共享一个桶）；
//       instrument 为空 表示对该账户的所有合约生效；
//       两者都填 = 针对该账户的该合约。
//   - 一笔报单会命中所有适用的规则（全局、账户级、合约级、账户+合约级可同时
//     生效），全部令牌充足才允许发送；
//   - 校验与消耗分离：canSend 只判断不消耗，tryAcquire 校验通过后一次性消耗
//     所有适用规则各 1 个令牌；令牌不足时不消耗任何规则。
//   - 时间使用单调时钟（steady_clock），不依赖系统时间跳变。
//   - 内部加锁，可被多线程并发调用。
// ---------------------------------------------------------------------------

struct RateLimitRule {
    uint64_t accountId = 0;   // 0 表示所有账户
    std::string instrument;   // 空串表示所有合约
    double qps = 0.0;         // 每秒允许报单数；<= 0 表示不限制，非有限值视为非法（删除规则）
};

class OrderRateLimiter {
public:
    OrderRateLimiter() = default;
    OrderRateLimiter(const OrderRateLimiter&) = delete;
    OrderRateLimiter& operator=(const OrderRateLimiter&) = delete;

    // 添加/覆盖规则：相同 (accountId, instrument) 的规则后添加的生效。
    // qps >= 1 时桶容量为 qps；0 < qps < 1 时桶容量为 1（每 1/qps 秒补 1 个令牌）。
    void addRule(const RateLimitRule& rule);

    // 当前时间下所有适用规则的令牌是否都足够（不消耗）。
    bool canSend(const Order& order) const;

    // 指定时间下所有适用规则的令牌是否都足够（不消耗）。
    bool canSend(const Order& order, double nowSeconds) const;

    // 校验并消耗令牌；任一适用规则令牌不足返回 false（不消耗任何规则）。
    // nowSeconds 应单调不减；若传入比上次更小的时间，按“未经过时间”处理且不回拨状态。
    bool tryAcquire(const Order& order, double nowSeconds);

    // 用当前 steady_clock 时间调用 tryAcquire 的便捷重载。
    bool tryAcquire(const Order& order);

    // 清空所有令牌桶（测试用）：桶重新回到满令牌状态。
    void resetBuckets();

private:
    struct RuleKey {
        uint64_t accountId = 0;
        std::string instrument;
        bool operator==(const RuleKey& other) const noexcept {
            return accountId == other.accountId && instrument == other.instrument;
        }
    };

    struct RuleKeyHash {
        std::size_t operator()(const RuleKey& key) const noexcept;
    };

    struct Bucket {
        double tokens = 0.0;
        double lastRefill = 0.0;
        bool initialized = false;
    };

    // 把桶按当前时间补满（不超过桶容量 max(1, qps)）。
    static double refilledTokens(const Bucket& bucket, double qps, double now);

    static double steadyNowSeconds();

    mutable std::mutex m_mutex;
    std::unordered_map<RuleKey, double, RuleKeyHash> m_rules;    // key -> qps
    std::unordered_map<RuleKey, Bucket, RuleKeyHash> m_buckets;  // key -> 桶
    std::vector<const RuleKey*> m_scratch;  // tryAcquire 复用的临时列表，避免热路径分配
};

}  // namespace cpptest::rate
