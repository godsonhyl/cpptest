#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/types.hpp"
#include "common/utils.hpp"

namespace cpptest::risk {

// ---------------------------------------------------------------------------
// 题目 2：风控设计
//
// 对外接口约定：
//   - Order            策略报单（accountId 对应产品）
//   - RiskContext      风控所需的产品/组合状态只读视图（由外部持仓/统计模块提供）
//   - RiskRule         单条风控规则接口
//   - GlobalRisk       全局风控：对所有产品生效的规则
//   - ProductRisk      产品风控：按产品（账户）组织的规则
//   - Risk             风控入口：bool check(const Order&)，先查全局风控再查产品风控
//
// 扩展方式：
//   - 新产品：risk.product().addRule(accountId, ...) 注册规则，其它产品不受影响。
//   - 新规则：实现 RiskRule，注册到对应产品；若对所有产品生效（如全局禁买某
//     股票），注册到 risk.global()，产品规则无需改动。
// ---------------------------------------------------------------------------

// 判断股票代码是否属于创业板（300/301 开头）。
inline bool isChiNext(std::string_view instrumentId) noexcept {
    return instrumentId.compare(0, 3, "300") == 0 ||
           instrumentId.compare(0, 3, "301") == 0;
}

// 风控计算所需的只读数据来源。实际系统中由持仓管理/统计模块实现。
class RiskContext {
public:
    virtual ~RiskContext() = default;

    // 产品总市值。
    virtual double totalMarketValue(uint64_t accountId) const = 0;

    // 产品持有某只股票的市值。
    virtual double positionValue(uint64_t accountId,
                                 std::string_view instrumentId) const = 0;

    // 产品持有创业板股票的市值合计。
    virtual double chiNextMarketValue(uint64_t accountId) const = 0;

    // 产品撤单率，范围 [0, 1]。
    virtual double cancelRatio(uint64_t accountId) const = 0;

    // 某股票代码是否属于商品期货合约。
    virtual bool isCommodityFutures(std::string_view instrumentId) const = 0;
};

// 单条风控规则。check 返回 true 表示通过该规则（允许报单）。
class RiskRule {
public:
    virtual ~RiskRule() = default;

    // 规则名称，用于日志/排查。
    virtual std::string_view name() const noexcept = 0;

    // 校验报单；返回 false 表示拒绝。
    virtual bool check(const Order& order, const RiskContext& context) const = 0;
};

// ---------------------------------------------------------------------------
// 全局风控：对所有产品生效的规则集合。
// 例：突然要求所有产品（A/B/C）都不能交易 123456.SH —— 在 global() 上注册
// 一条 BannedInstrumentRule 即可，所有产品的风控配置无需修改。
// ---------------------------------------------------------------------------
class GlobalRisk {
public:
    void addRule(std::unique_ptr<RiskRule> rule);

    // 依次检查所有全局规则；任一不通过返回 false。
    bool check(const Order& order, const RiskContext& context) const;

private:
    std::vector<std::unique_ptr<RiskRule>> m_rules;
};

// ---------------------------------------------------------------------------
// 产品风控：按产品（accountId）组织的规则集合。
// 每个产品可以有自己的规则组合；未配置规则的产品默认放行。
// ---------------------------------------------------------------------------
class ProductRisk {
public:
    // 为指定产品（账户）注册规则；同一产品可以注册多条规则。
    void addRule(uint64_t accountId, std::unique_ptr<RiskRule> rule);

    // 依次检查该产品的规则；任一不通过返回 false。
    bool check(const Order& order, const RiskContext& context) const;

private:
    std::unordered_map<uint64_t, std::vector<std::unique_ptr<RiskRule>>> m_rules;
};

// ---------------------------------------------------------------------------
// 风控系统入口：组合全局风控与产品风控。
// ---------------------------------------------------------------------------
class Risk {
public:
    Risk() = default;
    Risk(const Risk&) = delete;
    Risk& operator=(const Risk&) = delete;

    // 初始化：绑定只读数据来源，必须在 check 之前调用。
    // context 生命周期必须长于 Risk（Risk 只保存指针，不拥有 context）。
    void init(const RiskContext* context) noexcept { m_context = context; }

    // 全局风控（对所有产品生效）。
    GlobalRisk& global() noexcept { return m_global; }
    const GlobalRisk& global() const noexcept { return m_global; }

    // 产品风控（按账户配置）。
    ProductRisk& product() noexcept { return m_product; }
    const ProductRisk& product() const noexcept { return m_product; }

    // 风控入口：先检查全局规则，再检查该产品规则；全部通过返回 true。
    // 未初始化 context 时按“失败关闭”原则返回 false。
    bool check(const Order& order) const;

private:
    const RiskContext* m_context = nullptr;
    GlobalRisk m_global;
    ProductRisk m_product;
};

// ---------------------------------------------------------------------------
// 全局规则：禁止交易指定股票代码。
// ---------------------------------------------------------------------------
class BannedInstrumentRule final : public RiskRule {
public:
    explicit BannedInstrumentRule(std::string_view bannedInstrument);

    std::string_view name() const noexcept override { return "BannedInstrument"; }

    bool check(const Order& order, const RiskContext& context) const override;

private:
    std::string m_banned;
};

// 产品规则：创业板股票市值不超过产品总市值的 limit（产品 A：0.30）。
class ChiNextMarketValueRule final : public RiskRule {
public:
    explicit ChiNextMarketValueRule(double limit) noexcept : m_limit(limit) {}

    std::string_view name() const noexcept override { return "ChiNextMarketValue"; }

    bool check(const Order& order, const RiskContext& context) const override;

private:
    double m_limit;
};

// 产品规则：单只股票市值占产品总市值比重不超过 limit（产品 A：0.05，产品 C：0.10）。
class SingleStockWeightRule final : public RiskRule {
public:
    explicit SingleStockWeightRule(double limit) noexcept : m_limit(limit) {}

    std::string_view name() const noexcept override { return "SingleStockWeight"; }

    bool check(const Order& order, const RiskContext& context) const override;

private:
    double m_limit;
};

// 产品规则：禁止持有/交易创业板股票（产品 B）。
class NoChiNextRule final : public RiskRule {
public:
    std::string_view name() const noexcept override { return "NoChiNext"; }

    bool check(const Order& order, const RiskContext& context) const override;
};

// 产品规则：撤单率不超过 limit（产品 B：0.50）。
class CancelRatioRule final : public RiskRule {
public:
    explicit CancelRatioRule(double limit) noexcept : m_limit(limit) {}

    std::string_view name() const noexcept override { return "CancelRatio"; }

    bool check(const Order& order, const RiskContext& context) const override;

private:
    double m_limit;
};

// 产品规则：禁止交易商品期货（产品 C）。
class NoCommodityFuturesRule final : public RiskRule {
public:
    std::string_view name() const noexcept override { return "NoCommodityFutures"; }

    bool check(const Order& order, const RiskContext& context) const override;
};

// 演示初始化（对应题目中的产品 A/B/C 配置），其中包含全局禁买规则示例。
void initDemoRisk(Risk& risk, const RiskContext& context);

}  // namespace cpptest::risk
