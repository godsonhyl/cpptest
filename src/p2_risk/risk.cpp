#include "p2_risk/risk.hpp"

#include <utility>

#include "common/utils.hpp"

namespace cpptest::risk {

namespace {
// 浮点比较容差，避免 0.05 之类的阈值因精度误差误拒。
constexpr double kEps = 1e-12;
}  // namespace

// ------------------------------ 规则实现 ------------------------------

BannedInstrumentRule::BannedInstrumentRule(std::string_view bannedInstrument)
    : m_banned(bannedInstrument) {}

bool BannedInstrumentRule::check(const Order& order, const RiskContext&) const {
    return toView(order.instrumentId) != m_banned;
}

bool ChiNextMarketValueRule::check(const Order& order, const RiskContext& context) const {
    if (!isChiNext(toView(order.instrumentId))) {
        return true;  // 非创业板报单不触碰该规则
    }
    const double total = context.totalMarketValue(order.accountId);
    if (total <= 0.0) {
        return true;  // 尚无市值，无法计算比例，放行
    }
    const double chiNext = context.chiNextMarketValue(order.accountId);
    return chiNext <= m_limit * total + kEps;
}

bool SingleStockWeightRule::check(const Order& order, const RiskContext& context) const {
    const double total = context.totalMarketValue(order.accountId);
    if (total <= 0.0) {
        return true;
    }
    const double position =
        context.positionValue(order.accountId, toView(order.instrumentId));
    return position <= m_limit * total + kEps;
}

bool NoChiNextRule::check(const Order& order, const RiskContext&) const {
    return !isChiNext(toView(order.instrumentId));
}

bool CancelRatioRule::check(const Order& order, const RiskContext& context) const {
    return context.cancelRatio(order.accountId) <= m_limit + kEps;
}

bool NoCommodityFuturesRule::check(const Order& order, const RiskContext& context) const {
    return !context.isCommodityFutures(toView(order.instrumentId));
}

// ------------------------------ 全局风控 ------------------------------

void GlobalRisk::addRule(std::unique_ptr<RiskRule> rule) {
    if (rule) {
        m_rules.push_back(std::move(rule));
    }
}

bool GlobalRisk::check(const Order& order, const RiskContext& context) const {
    for (const auto& rule : m_rules) {
        if (!rule->check(order, context)) {
            return false;
        }
    }
    return true;
}

// ------------------------------ 产品风控 ------------------------------

void ProductRisk::addRule(uint64_t accountId, std::unique_ptr<RiskRule> rule) {
    if (rule) {
        m_rules[accountId].push_back(std::move(rule));
    }
}

bool ProductRisk::check(const Order& order, const RiskContext& context) const {
    const auto it = m_rules.find(order.accountId);
    if (it == m_rules.end()) {
        return true;  // 未配置规则的产品默认放行
    }
    for (const auto& rule : it->second) {
        if (!rule->check(order, context)) {
            return false;
        }
    }
    return true;
}

// ------------------------------ 风控入口 ------------------------------

bool Risk::check(const Order& order) const {
    if (m_context == nullptr) {
        return false;  // 未初始化：失败关闭
    }
    // 1. 全局风控：对所有产品生效，成本低且能快速拒绝，先检查。
    if (!m_global.check(order, *m_context)) {
        return false;
    }
    // 2. 产品风控：按账户检查该产品自己的规则。
    return m_product.check(order, *m_context);
}

void initDemoRisk(Risk& risk, const RiskContext& context) {
    risk.init(&context);

    // 产品 A（accountId=1）：创业板市值 <= 30%，单只股票 <= 5%。
    risk.product().addRule(1, std::make_unique<ChiNextMarketValueRule>(0.30));
    risk.product().addRule(1, std::make_unique<SingleStockWeightRule>(0.05));

    // 产品 B（accountId=2）：不能持有创业板，撤单率 <= 50%。
    risk.product().addRule(2, std::make_unique<NoChiNextRule>());
    risk.product().addRule(2, std::make_unique<CancelRatioRule>(0.50));

    // 产品 C（accountId=3）：单只股票 <= 10%，不能交易商品期货。
    risk.product().addRule(3, std::make_unique<SingleStockWeightRule>(0.10));
    risk.product().addRule(3, std::make_unique<NoCommodityFuturesRule>());

    // 全局风控示例：所有产品（A/B/C）都不能交易 123456.SH。
    // 新增这条需求只需在全局风控上注册一行，不需要修改任何产品配置。
    risk.global().addRule(std::make_unique<BannedInstrumentRule>("123456.SH"));
}

}  // namespace cpptest::risk
