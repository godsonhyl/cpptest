#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

#include "p1_quote/quote.hpp"
#include "p2_risk/risk.hpp"
#include "p3_dispatch/dispatch.hpp"
#include "p3_dispatch/observer_dispatch.hpp"
#include "p4_strategy/strategy.hpp"

namespace {

// ---------------- Problem 2 demo: in-memory RiskContext ----------------
class DemoRiskContext final : public cpptest::risk::RiskContext {
public:
    double totalMarketValue(uint64_t) const override { return 1000.0; }

    double positionValue(uint64_t accountId,
                         std::string_view instrumentId) const override {
        for (const auto& p : m_positions) {
            if (p.accountId == accountId && p.instrument == instrumentId) {
                return p.value;
            }
        }
        return 0.0;
    }

    double chiNextMarketValue(uint64_t accountId) const override {
        double total = 0.0;
        for (const auto& p : m_positions) {
            if (p.accountId == accountId && cpptest::risk::isChiNext(p.instrument)) {
                total += p.value;
            }
        }
        return total;
    }

    double cancelRatio(uint64_t accountId) const override {
        for (const auto& r : m_cancelRatios) {
            if (r.accountId == accountId) return r.ratio;
        }
        return 0.0;
    }

    bool isCommodityFutures(std::string_view instrumentId) const override {
        return instrumentId.compare(0, 2, "CF") == 0;
    }

    void addPosition(uint64_t accountId, const char* instrument, double value) {
        m_positions.push_back(Position{accountId, instrument, value});
    }
    void setCancelRatio(uint64_t accountId, double ratio) {
        m_cancelRatios.push_back(CancelRatio{accountId, ratio});
    }

private:
    struct Position {
        uint64_t accountId;
        std::string instrument;
        double value;
    };
    struct CancelRatio {
        uint64_t accountId;
        double ratio;
    };
    std::vector<Position> m_positions;
    std::vector<CancelRatio> m_cancelRatios;
};

// ---------------- Problem 3 demo modules ----------------
class ModuleA {
public:
    void onRtnOrder(const cpptest::OrderRtn& rtn) {
        std::cout << "[ModuleA] rtn order " << rtn.orderId << '\n';
    }
};

class ModuleB {
public:
    void onRtnOrder(const cpptest::OrderRtn& rtn) {
        std::cout << "[ModuleB] rtn order " << rtn.orderId << '\n';
    }
};

class ModuleC {
public:
    void onRtnOrder(const cpptest::OrderRtn& rtn) {
        std::cout << "[ModuleC] rtn order " << rtn.orderId << '\n';
    }
};

void makeOrder(const char* instrument, uint64_t account, int32_t qty,
               cpptest::Order& order) {
    order = cpptest::Order{};
    const std::size_t n = std::min(std::strlen(instrument),
                                   sizeof(order.instrumentId) - 1);
    std::memcpy(order.instrumentId, instrument, n);
    order.instrumentId[n] = '\0';
    order.accountId = account;
    order.price = 10.0;
    order.qty = qty;
}

}  // namespace

int main() {
    using namespace cpptest;

    // -------- Problem 1 --------
    std::cout << "=== Problem 1 ===\n";
    MarketDataA a{};
    std::strncpy(a.instrumentId, "600000.SH", sizeof(a.instrumentId) - 1);
    a.bidPrice1 = 9.9;
    a.askPrice1 = 10.1;
    a.askVolume1 = 100;
    a.bidVolume1 = 300;
    onQuoteA(a);

    MarketDataB b;
    b.code = "000001.SZ";
    b.bidPrice[0] = 9.8;
    b.askPrice[0] = 10.0;
    onQuoteB(b);
    std::cout << "weighted A: " << weightedMidPrice(a) << '\n';

    // -------- Problem 2 --------
    std::cout << "\n=== Problem 2 ===\n";
    DemoRiskContext ctx;
    ctx.addPosition(1, "300001.SZ", 250.0);  // A: ChiNext 25%
    ctx.setCancelRatio(2, 0.6);              // B: cancel ratio 60% -> reject

    risk::Risk risk;
    risk::initDemoRisk(risk, ctx);

    Order order;
    makeOrder("600000.SH", 1, 100, order);
    std::cout << "A 600000.SH allowed: " << risk.check(order) << '\n';
    makeOrder("123456.SH", 1, 100, order);
    std::cout << "A 123456.SH (global ban) allowed: " << risk.check(order) << '\n';
    makeOrder("300001.SZ", 2, 100, order);
    std::cout << "B 300001.SZ allowed: " << risk.check(order) << '\n';
    makeOrder("600000.SH", 2, 100, order);
    std::cout << "B 600000.SH (cancel ratio) allowed: " << risk.check(order) << '\n';

    // -------- Problem 3 --------
    std::cout << "\n=== Problem 3 ===\n";
    dispatch::OrderRtnDispatcher dispatcher;
    ModuleA moduleA;
    ModuleB moduleB;
    ModuleC moduleC;
    dispatcher.subscribe(&moduleA, &ModuleA::onRtnOrder);
    dispatcher.subscribe(&moduleB, &ModuleB::onRtnOrder);
    dispatcher.subscribe(&moduleC, &ModuleC::onRtnOrder);

    dispatch::Api api(dispatcher);
    OrderRtn rtn;
    rtn.orderId = 42;
    api.onRtnOrder(rtn);

    // 第二种实现：显式观察者接口 + 命名适配器（无匿名 lambda）。
    std::cout << "--- Problem 3 (observer implementation) ---\n";
    dispatch::observer::OrderRtnHandlerList handlers;
    handlers.add(&moduleA, &ModuleA::onRtnOrder);
    handlers.add(&moduleB, &ModuleB::onRtnOrder);
    handlers.add(&moduleC, &ModuleC::onRtnOrder);
    dispatch::observer::Api observerApi(handlers);
    rtn.orderId = 43;
    observerApi.onRtnOrder(rtn);

    // -------- Problem 4 --------
    std::cout << "\n=== Problem 4 ===\n";
    strategy::Strategy strategy(true);  // internal routing
    strategy.setSignalBuilder([](const MarketData& md, Order& out) {
        makeOrder(md.instrumentId, 1, 100, out);
        out.price = md.lastPrice;
        return true;
    });
    strategy.setRtnHandler([](const OrderRtn& r) {
        std::cout << "[Strategy] rtn order " << r.orderId
                  << " filled=" << r.filledQty << '/' << r.qty << '\n';
    });

    MarketData md{};
    std::strncpy(md.instrumentId, "600000.SH", sizeof(md.instrumentId) - 1);
    md.lastPrice = 10.0;
    strategy.onMarketData(md);

    // Internal returns are delivered asynchronously by the strategy's worker.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    return 0;
}
