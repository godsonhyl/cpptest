#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "p1_quote/quote.hpp"
#include "p2_risk/risk.hpp"
#include "p3_dispatch/dispatch.hpp"
#include "p3_dispatch/observer_dispatch.hpp"
#include "p4_strategy/strategy.hpp"

namespace {

int g_failed = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ": "    \
                      << #cond << '\n';                                   \
            ++g_failed;                                                   \
        }                                                                 \
    } while (0)

using namespace cpptest;

// ======================= Problem 1 =======================
void testProblem1() {
    MarketDataA a{};
    std::strncpy(a.instrumentId, "600000.SH", sizeof(a.instrumentId) - 1);
    a.bidPrice1 = 9.0;
    a.askPrice1 = 11.0;
    a.bidVolume1 = 100;
    a.askVolume1 = 300;
    a.bidPrice2 = 8.0;
    a.askPrice2 = 12.0;

    MarketDataB b;
    b.code = "000001.SZ";
    b.bidPrice[0] = 4.0;
    b.askPrice[0] = 6.0;
    b.bidVolume[0] = 10;
    b.askVolume[0] = 30;

    // 通用访问层：两家券商返回同一语义的数据。
    CHECK(quote_access::symbol(a) == "600000.SH");
    CHECK(quote_access::symbol(b) == "000001.SZ");
    CHECK(quote_access::bidPrice(a, 0) == 9.0);
    CHECK(quote_access::askPrice(a, 0) == 11.0);
    CHECK(quote_access::bidPrice(a, 1) == 8.0);
    CHECK(quote_access::askPrice(a, 1) == 12.0);
    CHECK(quote_access::bidVolume(a, 0) == 100);
    CHECK(quote_access::askVolume(a, 0) == 300);
    CHECK(quote_access::bidPrice(b, 0) == 4.0);
    CHECK(quote_access::askPrice(b, 0) == 6.0);

    // printMidPrice 正确输出。
    std::ostringstream captured;
    std::streambuf* old = std::cout.rdbuf(captured.rdbuf());
    onQuoteA(a);
    onQuoteB(b);
    std::cout.rdbuf(old);
    CHECK(captured.str() ==
          "symbol:600000.SH,mid price:10\nsymbol:000001.SZ,mid price:5\n");

    // 新券商 C：只新增 QuoteAccess 特化，同一份 printMidPrice 无需改动。
    MarketDataC c;
    c.symbol = "300001.SZ";
    c.bid[0] = 7.0;
    c.ask[0] = 9.0;
    c.bidQty[0] = 1;
    c.askQty[0] = 1;
    captured.str("");
    captured.clear();
    old = std::cout.rdbuf(captured.rdbuf());
    onQuoteC(c);
    std::cout.rdbuf(old);
    CHECK(captured.str() == "symbol:300001.SZ,mid price:8\n");
    CHECK(weightedMidPrice(c) == 8.0);

    // 新算法一份实现，对所有券商通用。
    // 加权中间价 = (bid*askVol + ask*bidVol) / (bidVol+askVol)
    const double wa = weightedMidPrice(a);
    CHECK(wa > 9.0 + 1e-9 && wa < 11.0 - 1e-9);
    const double wb = weightedMidPrice(b);
    CHECK(wb == (4.0 * 30.0 + 6.0 * 10.0) / (10.0 + 30.0));

    // 无拷贝检查：printMidPrice 的参数是 const&（编译期约束）。
    static_assert(std::is_same<decltype(&printMidPrice<MarketDataA>),
                               void (*)(const MarketDataA&)>::value,
                  "printMidPrice must take the whole quote by const&");
    static_assert(std::is_same<decltype(&printMidPrice<MarketDataB>),
                               void (*)(const MarketDataB&)>::value,
                  "printMidPrice must take the whole quote by const&");
}

// ======================= Problem 2 =======================
class TestRiskContext final : public risk::RiskContext {
public:
    double totalMarketValue(uint64_t) const override { return 100.0; }
    double positionValue(uint64_t accountId,
                         std::string_view instrument) const override {
        for (const auto& p : positions) {
            if (p.account == accountId && p.instrument == instrument) {
                return p.value;
            }
        }
        return 0.0;
    }
    double chiNextMarketValue(uint64_t accountId) const override {
        double total = 0.0;
        for (const auto& p : positions) {
            if (p.account == accountId && risk::isChiNext(p.instrument)) {
                total += p.value;
            }
        }
        return total;
    }
    double cancelRatio(uint64_t accountId) const override {
        for (const auto& c : ratios) {
            if (c.account == accountId) return c.ratio;
        }
        return 0.0;
    }
    bool isCommodityFutures(std::string_view instrument) const override {
        return instrument.compare(0, 2, "CF") == 0;
    }

    struct Position {
        uint64_t account;
        std::string instrument;
        double value;
    };
    struct Ratio {
        uint64_t account;
        double ratio;
    };
    std::vector<Position> positions;
    std::vector<Ratio> ratios;
};

Order makeOrder(const char* instrument, uint64_t account) {
    Order order;
    std::strncpy(order.instrumentId, instrument, sizeof(order.instrumentId) - 1);
    order.accountId = account;
    order.qty = 100;
    order.price = 10.0;
    return order;
}

void testProblem2() {
    TestRiskContext ctx;
    ctx.positions = {{1, "300001.SZ", 4.0},    // 产品A: 创业板 4% <= 30%
                     {1, "600000.SH", 4.0},    // 产品A: 单票 4% <= 5%
                     {3, "600000.SH", 15.0}};  // 产品C: 单票 15% > 10%
    ctx.ratios = {{2, 0.3}};

    risk::Risk r;
    risk::initDemoRisk(r, ctx);

    // 全局：所有产品禁买 123456.SH。
    for (uint64_t account : {1u, 2u, 3u}) {
        CHECK(!r.check(makeOrder("123456.SH", account)));
    }

    // 产品A：创业板 <= 30%，单票 <= 5%。
    CHECK(r.check(makeOrder("600000.SH", 1)));
    CHECK(r.check(makeOrder("300001.SZ", 1)));  // 创业板 4% <= 30%，单票 4% <= 5%
    // 再装入 7 只创业板股票（每只 4%，单票均 <= 5%），合计 32% > 30%。
    for (int i = 2; i <= 8; ++i) {
        const std::string code = "30000" + std::to_string(i) + ".SZ";
        ctx.positions.push_back({1, code, 4.0});
    }
    CHECK(!r.check(makeOrder("300002.SZ", 1)));  // 创业板合计 32% > 30%

    // 产品B：不能创业板，撤单率 <= 50%。
    CHECK(!r.check(makeOrder("300001.SZ", 2)));
    CHECK(r.check(makeOrder("600000.SH", 2)));
    CHECK(r.check(makeOrder("000001.SZ", 2)));  // 非创业板，撤单率 0.3 <= 0.5
    ctx.ratios = {{2, 0.6}};
    CHECK(!r.check(makeOrder("600000.SH", 2)));

    // 产品C：单票 <= 10%，不能商品期货。
    CHECK(!r.check(makeOrder("600000.SH", 3)));
    CHECK(!r.check(makeOrder("CF001", 3)));
    // 产品B 撤单率 0.6 > 0.5 时仍被拒（上面的 000001.SZ 此时不通过）。
    CHECK(!r.check(makeOrder("000001.SZ", 2)));
    ctx.ratios = {{2, 0.3}};
    CHECK(r.check(makeOrder("000001.SZ", 2)));  // 撤单率恢复后放行：B 未配置单票规则

    // 未初始化：失败关闭。
    risk::Risk uninit;
    CHECK(!uninit.check(makeOrder("600000.SH", 1)));

    // 扩展性：新增产品D，只需在 product() 上注册规则，无需改框架。
    r.product().addRule(4, std::make_unique<risk::NoChiNextRule>());
    CHECK(!r.check(makeOrder("300001.SZ", 4)));
    CHECK(r.check(makeOrder("600000.SH", 4)));

    // 新增产品E + 全局风控新增规则：只加一行，不影响已有产品配置。
    r.global().addRule(std::make_unique<risk::BannedInstrumentRule>("000001.SZ"));
    CHECK(!r.check(makeOrder("000001.SZ", 1)));
    CHECK(!r.check(makeOrder("000001.SZ", 4)));
}

// ======================= Problem 3 =======================
struct ModuleA {
    std::vector<uint64_t> ids;
    void onRtnOrder(const OrderRtn& r) { ids.push_back(r.orderId); }
};
struct ModuleB {
    std::vector<uint64_t> ids;
    void onRtnOrder(const OrderRtn& r) { ids.push_back(r.orderId); }
};
struct ModuleC {
    std::vector<uint64_t> ids;
    void onRtnOrder(const OrderRtn& r) { ids.push_back(r.orderId); }
};
struct ModuleD {
    std::vector<uint64_t> ids;
    void onRtnOrder(const OrderRtn& r) { ids.push_back(r.orderId); }
};

void testProblem3() {
    dispatch::OrderRtnDispatcher dispatcher;
    ModuleA a;
    ModuleB b;
    ModuleC c;

    // 模块之间无公共基类，彼此独立；只通过订阅接入。
    dispatcher.subscribe(&a, &ModuleA::onRtnOrder);
    dispatcher.subscribe(&b, &ModuleB::onRtnOrder);
    dispatcher.subscribe(&c, &ModuleC::onRtnOrder);

    dispatch::Api api(dispatcher);
    OrderRtn rtn;
    rtn.orderId = 7;
    api.onRtnOrder(rtn);

    CHECK(a.ids == std::vector<uint64_t>{7});
    CHECK(b.ids == std::vector<uint64_t>{7});
    CHECK(c.ids == std::vector<uint64_t>{7});

    // 新增 ModuleD 不需要修改 Api。
    ModuleD d;
    const auto dToken = dispatcher.subscribe(&d, &ModuleD::onRtnOrder);
    rtn.orderId = 8;
    api.onRtnOrder(rtn);
    CHECK(d.ids == std::vector<uint64_t>{8});
    CHECK(a.ids == (std::vector<uint64_t>{7, 8}));

    // 退订后不再收到。
    dispatcher.unsubscribe(dToken);
    rtn.orderId = 9;
    api.onRtnOrder(rtn);
    CHECK(d.ids == std::vector<uint64_t>{8});
    CHECK(a.ids == (std::vector<uint64_t>{7, 8, 9}));
}

namespace ds = dispatch::observer;

// 在回调里退订指定 token 的订阅者（测试回调内退订）。
struct CancellingModule {
    ds::OrderRtnHandlerList* handlers = nullptr;
    ds::OrderRtnHandlerList::Token victim = 0;
    std::size_t calls = 0;
    void onRtnOrder(const OrderRtn&) {
        ++calls;
        if (victim != 0) {
            handlers->remove(victim);
            victim = 0;
        }
    }
};

// 在回调里新增一个 ModuleD 订阅者（测试回调内注册）。
struct SubscribingModule {
    ds::OrderRtnHandlerList* handlers = nullptr;
    std::size_t calls = 0;
    ModuleD late;
    void onRtnOrder(const OrderRtn& rtn) {
        ++calls;
        if (calls == 1) {
            handlers->add(&late, &ModuleD::onRtnOrder);
        }
        (void)rtn;
    }
};

// 题 3 的第二种实现：显式观察者接口 + 命名适配器，无匿名 lambda。
void testProblem3Observer() {
    ds::OrderRtnHandlerList handlers;
    ModuleA a;
    ModuleB b;
    ModuleC c;

    // 模块之间无公共基类，彼此独立；注册时只需传入成员函数指针。
    handlers.add(&a, &ModuleA::onRtnOrder);
    handlers.add(&b, &ModuleB::onRtnOrder);
    handlers.add(&c, &ModuleC::onRtnOrder);

    ds::Api api(handlers);
    OrderRtn rtn;
    rtn.orderId = 21;
    api.onRtnOrder(rtn);
    CHECK(a.ids == std::vector<uint64_t>{21});
    CHECK(b.ids == std::vector<uint64_t>{21});
    CHECK(c.ids == std::vector<uint64_t>{21});

    // 新增 ModuleD 不需要修改 Api。
    ModuleD d;
    const auto dToken = handlers.add(&d, &ModuleD::onRtnOrder);
    rtn.orderId = 22;
    api.onRtnOrder(rtn);
    CHECK(d.ids == std::vector<uint64_t>{22});
    CHECK(a.ids == (std::vector<uint64_t>{21, 22}));

    // 退订后不再收到。
    handlers.remove(dToken);
    rtn.orderId = 23;
    api.onRtnOrder(rtn);
    CHECK(d.ids == std::vector<uint64_t>{22});
    CHECK(a.ids == (std::vector<uint64_t>{21, 22, 23}));

    // 回调中继续注册/退订不会死锁或破坏遍历。
    ModuleD late;
    handlers.add(&late, &ModuleD::onRtnOrder);
    rtn.orderId = 24;
    api.onRtnOrder(rtn);
    CHECK(late.ids == std::vector<uint64_t>{24});

    // 回调内退订另一个订阅者：不死锁；被退订者本轮不再收到（alive 标志语义），
    // 后续分发也不再收到。
    {
        ds::OrderRtnHandlerList list;
        // canceller 先注册，victim 后注册：canceller 回调里退订 victim 时，
        // victim 尚未被本轮快照调用，应因 alive=false 被跳过。
        CancellingModule canceller;
        canceller.handlers = &list;
        list.add(&canceller, &CancellingModule::onRtnOrder);
        ModuleA victim;
        canceller.victim = list.add(&victim, &ModuleA::onRtnOrder);
        ds::Api listApi(list);
        rtn.orderId = 30;
        listApi.onRtnOrder(rtn);
        CHECK(canceller.calls == 1);
        CHECK(canceller.victim == 0);        // 已在回调中完成退订
        CHECK(victim.ids.empty());           // 本轮快照中的后续回调被跳过
        rtn.orderId = 31;
        listApi.onRtnOrder(rtn);
        CHECK(canceller.calls == 2);
        CHECK(victim.ids.empty());           // 之后也不再收到
    }

    // 回调内新增订阅者：不影响本轮快照，下一轮开始收到。
    {
        ds::OrderRtnHandlerList list;
        SubscribingModule adder;
        adder.handlers = &list;
        list.add(&adder, &SubscribingModule::onRtnOrder);
        ds::Api listApi(list);
        rtn.orderId = 40;
        listApi.onRtnOrder(rtn);
        CHECK(adder.calls == 1 && adder.late.ids.empty());
        rtn.orderId = 41;
        listApi.onRtnOrder(rtn);
        CHECK(adder.late.ids == std::vector<uint64_t>{41});
    }
}

// ======================= Problem 4 =======================
void copyInstrument(char (&dst)[20], const char* src) {
    const std::size_t n = std::strlen(src);
    const std::size_t len = n < sizeof(dst) - 1 ? n : sizeof(dst) - 1;
    std::memcpy(dst, src, len);
    dst[len] = '\0';
}

void testProblem4() {
    // 内部报单：onMarketData 持锁 -> sendOrderInternal -> 自行触发回报。
    // 不应死锁；回报在 onMarketData 返回后、通过同一个 onRtnOrder 完成。
    {
        strategy::Strategy s(true);
        std::mutex m;
        std::condition_variable cv;
        std::vector<OrderRtn> rtns;
        s.setSignalBuilder([](const MarketData& md, Order& out) {
            copyInstrument(out.instrumentId, md.instrumentId);
            out.accountId = 1;
            out.price = md.lastPrice;
            out.qty = 100;
            return true;
        });
        s.setRtnHandler([&](const OrderRtn& r) {
            std::lock_guard<std::mutex> lk(m);
            rtns.push_back(r);
            cv.notify_all();
        });

        MarketData md{};
        copyInstrument(md.instrumentId, "600000.SH");
        md.lastPrice = 10.5;
        s.onMarketData(md);

        {
            std::unique_lock<std::mutex> lk(m);
            CHECK(cv.wait_for(lk, std::chrono::seconds(2),
                              [&] { return rtns.size() == 1; }));
        }
        CHECK(rtns.size() == 1);
        CHECK(rtns[0].status == RtnStatus::Filled);
        CHECK(rtns[0].filledQty == 100);
        CHECK(rtns[0].qty == 100);
        CHECK(std::string(rtns[0].instrumentId) == "600000.SH");
    }

    // 外部报单：onMarketData 不触发回报；外部线程回调 onRtnOrder 才更新状态，
    // 与内部报单共用同一套处理逻辑（最终都进入 onRtnOrder）。
    {
        strategy::Strategy s(false);
        std::vector<OrderRtn> rtns;
        std::vector<Order> sent;
        s.setSignalBuilder([](const MarketData& md, Order& out) {
            copyInstrument(out.instrumentId, md.instrumentId);
            out.qty = 200;
            return true;
        });
        s.setExternalSender([&sent](const Order& o) { sent.push_back(o); });
        s.setRtnHandler([&rtns](const OrderRtn& r) { rtns.push_back(r); });

        MarketData md{};
        copyInstrument(md.instrumentId, "000001.SZ");
        s.onMarketData(md);
        CHECK(sent.size() == 1);
        CHECK(rtns.empty());

        OrderRtn rtn{};
        copyInstrument(rtn.instrumentId, "000001.SZ");
        rtn.orderId = sent[0].orderId;
        rtn.qty = sent[0].qty;
        rtn.filledQty = sent[0].qty;
        rtn.status = RtnStatus::Filled;
        s.onRtnOrder(rtn);
        CHECK(rtns.size() == 1);
        CHECK(rtns[0].filledQty == 200);
        CHECK(rtns[0].orderId == sent[0].orderId);
    }
}

}  // namespace

int main() {
    testProblem1();
    testProblem2();
    testProblem3();
    testProblem3Observer();
    testProblem4();

    if (g_failed == 0) {
        std::cout << "All tests passed.\n";
        return 0;
    }
    std::cerr << g_failed << " test(s) failed.\n";
    return 1;
}
