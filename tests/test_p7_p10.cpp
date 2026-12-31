#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "p7_orderbook/order_book.hpp"
#include "p8_ratelimit/rate_limiter.hpp"
#include "p9_queue/bounded_queue.hpp"
#include "p10_fanout/fanout.hpp"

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
using namespace cpptest::book;
using namespace cpptest::rate;
using namespace cpptest::queue;
using namespace cpptest::fanout;

// ======================= Problem 7 =======================
BookSnapshot snapshot(uint64_t seq) {
    BookSnapshot s;
    s.instrument = "600000.SH";
    s.seq = seq;
    s.bids = {{10.0, 100}, {9.9, 200}};
    s.asks = {{10.1, 150}, {10.2, 250}};
    return s;
}

BookDelta delta(uint64_t seq, bool isBid, double price, uint64_t qty) {
    BookDelta d;
    d.instrument = "600000.SH";
    d.seq = seq;
    d.isBid = isBid;
    d.price = price;
    d.qty = qty;
    return d;
}

void testProblem7() {
    // 无快照不能应用增量。
    {
        OrderBook book;
        CHECK(book.applyDelta(delta(1, true, 10.0, 50)) ==
              BookUpdateResult::NoSnapshot);
        CHECK(!book.synced());
    }

    // 快照 -> 应用增量 -> 删档 -> 最优价/中间价。
    {
        OrderBook book;
        CHECK(book.applySnapshot(snapshot(10)) == BookUpdateResult::Applied);
        CHECK(book.synced());
        CHECK(book.lastSeq() == 10);

        PriceLevel best;
        CHECK(book.bestBid(best) && best.price == 10.0 && best.qty == 100);
        CHECK(book.bestAsk(best) && best.price == 10.1 && best.qty == 150);
        double mid = 0.0;
        CHECK(book.midPrice(mid) && mid == 10.05);
        CHECK(book.bidQty(9.9) == 200);
        CHECK(book.bidDepth() == 2);
        CHECK(book.askDepth() == 2);

        // seq == 11：买一价改量。
        CHECK(book.applyDelta(delta(11, true, 10.0, 500)) ==
              BookUpdateResult::Applied);
        CHECK(book.bidQty(10.0) == 500);

        // seq == 12：删除买一价 -> 最优买价变成 9.9。
        CHECK(book.applyDelta(delta(12, true, 10.0, 0)) ==
              BookUpdateResult::Applied);
        CHECK(book.bestBid(best) && best.price == 9.9 && best.qty == 200);
        CHECK(book.bidDepth() == 1);
    }

    // 重复/旧增量忽略；快照更旧拒绝。
    {
        OrderBook book;
        CHECK(book.applySnapshot(snapshot(10)) == BookUpdateResult::Applied);
        CHECK(book.applyDelta(delta(11, true, 10.0, 120)) ==
              BookUpdateResult::Applied);
        // seq 11 再来一次：重复。
        CHECK(book.applyDelta(delta(11, true, 10.0, 120)) ==
              BookUpdateResult::DuplicateIgnored);
        // seq 9 < lastSeq：快照已覆盖。
        CHECK(book.applyDelta(delta(9, true, 10.0, 120)) ==
              BookUpdateResult::DuplicateIgnored);
        // 比当前更旧的快照：拒绝且不破坏盘口。
        CHECK(book.applySnapshot(snapshot(5)) == BookUpdateResult::StaleSnapshot);
        CHECK(book.synced() && book.lastSeq() == 11);
    }

    // 缺口：盘口失同步，直到新快照。
    {
        OrderBook book;
        CHECK(book.applySnapshot(snapshot(10)) == BookUpdateResult::Applied);
        CHECK(book.applyDelta(delta(13, true, 10.0, 120)) ==
              BookUpdateResult::GapDetected);
        CHECK(!book.synced());
        CHECK(book.bidDepth() == 0);  // 失同步后对外不暴露旧盘口

        // 失同步期间增量无法恢复，必须新快照。
        CHECK(book.applyDelta(delta(14, true, 10.0, 120)) ==
              BookUpdateResult::NoSnapshot);
        CHECK(book.applySnapshot(snapshot(20)) == BookUpdateResult::Applied);
        CHECK(book.synced() && book.lastSeq() == 20);
        CHECK(book.applyDelta(delta(21, true, 10.0, 120)) ==
              BookUpdateResult::Applied);
    }

    // 失同步后仍拒绝更旧快照（陈旧判定不依赖 synced）。
    {
        OrderBook book;
        CHECK(book.applySnapshot(snapshot(10)) == BookUpdateResult::Applied);
        CHECK(book.applyDelta(delta(13, true, 10.0, 120)) ==
              BookUpdateResult::GapDetected);
        CHECK(book.applySnapshot(snapshot(5)) == BookUpdateResult::StaleSnapshot);
        CHECK(!book.synced() && book.lastSeq() == 10);
        CHECK(book.applySnapshot(snapshot(20)) == BookUpdateResult::Applied);
    }

    // 合约不匹配的快照/增量拒绝。
    {
        OrderBook book;
        CHECK(book.applySnapshot(snapshot(10)) == BookUpdateResult::Applied);
        BookDelta wrong = delta(11, true, 10.0, 50);
        wrong.instrument = "000001.SZ";
        CHECK(book.applyDelta(wrong) == BookUpdateResult::InvalidMessage);
        CHECK(book.bidQty(10.0) == 100 && book.lastSeq() == 10);
        BookSnapshot other = snapshot(20);
        other.instrument = "000001.SZ";
        CHECK(book.applySnapshot(other) == BookUpdateResult::InvalidMessage);
        CHECK(book.synced() && book.lastSeq() == 10);
    }

    // 非法报文。
    {
        OrderBook book;
        CHECK(book.applySnapshot(snapshot(10)) == BookUpdateResult::Applied);
        CHECK(book.applyDelta(delta(0, true, 10.0, 10)) ==
              BookUpdateResult::InvalidMessage);
        CHECK(book.applyDelta(delta(11, true, 0.0, 10)) ==
              BookUpdateResult::InvalidMessage);
        CHECK(book.applyDelta(delta(11, true, 10.0, 10)) ==
              BookUpdateResult::Applied);
        // 非法快照不破坏现有盘口。
        BookSnapshot bad = snapshot(12);
        bad.bids.push_back({-1.0, 10});
        CHECK(book.applySnapshot(bad) == BookUpdateResult::InvalidMessage);
        // seq == 0 的快照非法。
        CHECK(book.applySnapshot(snapshot(0)) == BookUpdateResult::InvalidMessage);
        // 交叉盘口（买一价 >= 卖一价）的快照非法。
        BookSnapshot crossed = snapshot(12);
        crossed.bids = {{10.0, 100}};
        crossed.asks = {{10.0, 100}};
        CHECK(book.applySnapshot(crossed) == BookUpdateResult::InvalidMessage);
        // 空合约的快照非法。
        BookSnapshot noInstrument = snapshot(12);
        noInstrument.instrument.clear();
        CHECK(book.applySnapshot(noInstrument) == BookUpdateResult::InvalidMessage);
        CHECK(book.synced() && book.lastSeq() == 11);
    }
}

// ======================= Problem 8 =======================
Order makeOrder(uint64_t account, const char* instrument) {
    Order order;
    order.accountId = account;
    const std::size_t n = std::strlen(instrument);
    const std::size_t len = n < sizeof(order.instrumentId) - 1
                                ? n
                                : sizeof(order.instrumentId) - 1;
    std::memcpy(order.instrumentId, instrument, len);
    order.instrumentId[len] = '\0';
    order.price = 10.0;
    order.qty = 100;
    return order;
}

void testProblem8() {
    // 账户级限流 2 QPS：前两单通过，第三单拒绝；时间推进后可再通过。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 2.0});
        const Order order = makeOrder(1, "600000.SH");

        CHECK(limiter.tryAcquire(order, 100.0));
        CHECK(limiter.tryAcquire(order, 100.0));
        CHECK(!limiter.tryAcquire(order, 100.0));  // 桶空
        CHECK(!limiter.canSend(order, 100.0));     // 校验不消耗：时间不变仍为 0
        // 0.5 秒补 1 个令牌。
        CHECK(limiter.tryAcquire(order, 100.5));
        CHECK(!limiter.tryAcquire(order, 100.5));

        // 其它账户不受影响。
        CHECK(limiter.tryAcquire(makeOrder(2, "600000.SH"), 100.0));
    }

    // 多级规则同时生效：账户 10 QPS + 合约 5 QPS；合约限制更严。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 10.0});
        limiter.addRule(RateLimitRule{1, "600000.SH", 5.0});
        const Order stock = makeOrder(1, "600000.SH");
        int ok = 0;
        for (int i = 0; i < 10; ++i) {
            if (limiter.tryAcquire(stock, 200.0)) ++ok;
        }
        CHECK(ok == 5);  // 合约级是最严的瓶颈

        // 同账户另一合约只受账户级 10 QPS 限制。
        const Order other = makeOrder(1, "000001.SZ");
        // 账户桶已消耗 5 个（上面 5 次都同时消耗了账户桶）。
        int okOther = 0;
        for (int i = 0; i < 10; ++i) {
            if (limiter.tryAcquire(other, 200.0)) ++okOther;
        }
        CHECK(okOther == 5);
    }

    // 全局规则（accountId=0）对所有账户生效，共享一个桶。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{0, "", 2.0});
        CHECK(limiter.tryAcquire(makeOrder(1, "600000.SH"), 300.0));
        CHECK(limiter.tryAcquire(makeOrder(2, "000001.SZ"), 300.0));
        CHECK(!limiter.tryAcquire(makeOrder(3, "600000.SH"), 300.0));
    }

    // 失败时不消耗任何桶：账户规则有令牌、合约规则无令牌 -> 整体失败，
    // 账户规则也不能少令牌。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 2.0});
        limiter.addRule(RateLimitRule{1, "600000.SH", 1.0});
        const Order stock = makeOrder(1, "600000.SH");
        CHECK(limiter.tryAcquire(stock, 400.0));  // 两个桶各消耗 1
        CHECK(!limiter.tryAcquire(stock, 400.0));  // 合约桶空 -> 失败
        // 握有 1 个令牌的账户桶不应被上面的失败消耗：换合约应能通过。
        CHECK(limiter.tryAcquire(makeOrder(1, "000001.SZ"), 400.0));
    }

    // canSend 不消耗：连续调用多次不改变桶状态。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 1.0});
        const Order order = makeOrder(1, "600000.SH");
        CHECK(limiter.canSend(order));
        CHECK(limiter.canSend(order));
        CHECK(limiter.canSend(order, 500.0));
        CHECK(limiter.tryAcquire(order, 500.0));   // 消耗唯一一个令牌
        CHECK(!limiter.canSend(order, 500.0));     // 桶空
        CHECK(limiter.tryAcquire(order, 501.0));   // 1 秒后补回 1 个
    }

    // 无规则 -> 不限流。
    {
        OrderRateLimiter limiter;
        for (int i = 0; i < 1000; ++i) {
            CHECK(limiter.tryAcquire(makeOrder(1, "600000.SH")));
        }
    }

    // qps < 1：桶容量为 1，每 1/qps 秒补 1 个令牌（不会永久发不出去）。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 0.5});
        const Order order = makeOrder(1, "600000.SH");
        CHECK(limiter.tryAcquire(order, 100.0));   // 初始满桶 1 个
        CHECK(!limiter.tryAcquire(order, 100.0));
        CHECK(!limiter.tryAcquire(order, 101.0));  // 1 秒补 0.5 个
        CHECK(limiter.tryAcquire(order, 102.0));   // 2 秒补 1 个
        CHECK(!limiter.tryAcquire(order, 102.0));
    }

    // 时间回退不补令牌、也不回拨 lastRefill。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 5.0});
        const Order order = makeOrder(1, "600000.SH");
        CHECK(limiter.tryAcquire(order, 100.0));
        CHECK(limiter.tryAcquire(order, 100.0));
        CHECK(limiter.tryAcquire(order, 100.0));
        CHECK(limiter.tryAcquire(order, 100.0));
        CHECK(limiter.tryAcquire(order, 100.0));
        CHECK(!limiter.tryAcquire(order, 100.0));  // 桶空
        CHECK(!limiter.tryAcquire(order, 50.0));   // 时间回退不补令牌
        CHECK(!limiter.tryAcquire(order, 100.0));  // 回到原时间仍为空
        CHECK(limiter.tryAcquire(order, 100.2));   // 正常前进 0.2 秒补 1 个
    }

    // qps 非有限值（NaN/inf）视为非法配置：删除规则，不会因 NaN 比较被绕过。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 2.0});
        limiter.addRule(RateLimitRule{1, "", std::numeric_limits<double>::quiet_NaN()});
        const Order order = makeOrder(1, "600000.SH");
        int ok = 0;
        for (int i = 0; i < 100; ++i) {
            if (limiter.tryAcquire(order, 1.0)) ++ok;
        }
        CHECK(ok == 100);
    }

    // 并发：4 线程各抢 10 次，规则 5 QPS 且时间固定 -> 共 5 次成功。
    {
        OrderRateLimiter limiter;
        limiter.addRule(RateLimitRule{1, "", 5.0});
        std::atomic<int> ok{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                const Order order = makeOrder(1, "600000.SH");
                for (int i = 0; i < 10; ++i) {
                    if (limiter.tryAcquire(order, 600.0)) ++ok;
                }
            });
        }
        for (auto& th : threads) th.join();
        CHECK(ok.load() == 5);
    }
}

// ======================= Problem 9 =======================
void testProblem9() {
    // 环形队列基本 FIFO 与容量。
    {
        BoundedQueue<int> q(3);
        CHECK(q.empty());
        CHECK(q.push(1) && q.push(2) && q.push(3));
        CHECK(q.size() == 3);
        int v = 0;
        CHECK(q.peek(v) && v == 1);
        CHECK(q.pop(v) && v == 1);
        CHECK(q.push(4));
        CHECK(q.size() == 3);
        CHECK(q.pop(v) && v == 2);
        CHECK(q.pop(v) && v == 3);
        CHECK(q.pop(v) && v == 4);
        CHECK(!q.pop(v));
    }

    // DropOldest：满时丢最旧，保留最新；统计丢弃次数。
    {
        BoundedQueue<int> q(3, BoundedQueue<int>::OverflowPolicy::DropOldest);
        for (int i = 1; i <= 5; ++i) CHECK(q.push(i));
        CHECK(q.size() == 3);
        CHECK(q.droppedCount() == 2);
        int v = 0;
        CHECK(q.pop(v) && v == 3);
        CHECK(q.pop(v) && v == 4);
        CHECK(q.pop(v) && v == 5);
    }

    // 溢出后继续 push/pop：环形指针必须保持队列顺序（回归）。
    {
        BoundedQueue<int> q(3, BoundedQueue<int>::OverflowPolicy::DropOldest);
        CHECK(q.push(1) && q.push(2) && q.push(3) && q.push(4));  // 丢 1 -> 2,3,4
        int v = 0;
        CHECK(q.pop(v) && v == 2);
        CHECK(q.push(5));  // 期望 3,4,5
        CHECK(q.pop(v) && v == 3);
        CHECK(q.pop(v) && v == 4);
        CHECK(q.pop(v) && v == 5);
        CHECK(!q.pop(v));
        CHECK(q.droppedCount() == 1);
    }
    // clear() 保留累计 droppedCount。
    {
        BoundedQueue<int> q(1);
        CHECK(q.push(1) && q.push(2));
        q.clear();
        CHECK(q.empty());
        CHECK(q.droppedCount() == 1);
    }

    // DropNewest：满时拒绝新元素。
    {
        BoundedQueue<int> q(2, BoundedQueue<int>::OverflowPolicy::DropNewest);
        CHECK(q.push(1));
        CHECK(q.push(2));
        CHECK(!q.push(3));
        CHECK(q.droppedCount() == 1);
        int v = 0;
        CHECK(q.pop(v) && v == 1);
        CHECK(q.pop(v) && v == 2);
    }

    // 多线程：生产者不停推、消费者慢，队列始终不超过容量。
    {
        BoundedQueue<int> q(8, BoundedQueue<int>::OverflowPolicy::DropOldest);
        std::atomic<bool> stop{false};
        std::atomic<std::size_t> maxSize{0};
        std::thread producer([&] {
            for (int i = 0; i < 10000; ++i) {
                q.push(i);
                maxSize = std::max(maxSize.load(), q.size());
            }
            stop = true;
        });
        std::thread consumer([&] {
            int v = 0;
            while (!stop || !q.empty()) {
                q.pop(v);
            }
        });
        producer.join();
        consumer.join();
        CHECK(maxSize.load() <= 8);
        CHECK(q.empty());
        CHECK(q.droppedCount() > 0);  // 消费者慢，必然发生丢弃
    }
}

// ======================= Problem 10 =======================
void testProblem10() {
    // 两个订阅者：一个消费快、一个消费慢；慢的不影响快的拿最新数据。
    {
        BroadcastFanout<int> fanout(4);
        const auto fast = fanout.subscribe();
        const auto slow = fanout.subscribe();
        CHECK(fanout.subscriberCount() == 2);

        for (int i = 1; i <= 10; ++i) {
            fanout.publish(i);
            // 快订阅者每收到就取走。
            int v = 0;
            CHECK(fanout.pop(fast, v) && v == i);
        }
        // 快订阅者始终拿到了全部最新值。
        int v = 0;
        CHECK(!fanout.pop(fast, v));

        // 慢订阅者只保留了最后 4 条（7,8,9,10）。
        CHECK(fanout.backlog(slow) == 4);
        CHECK(fanout.droppedCount(slow) == 6);
        CHECK(fanout.droppedCount(fast) == 0);
        std::vector<int> remaining;
        while (fanout.pop(slow, v)) remaining.push_back(v);
        CHECK(remaining == (std::vector<int>{7, 8, 9, 10}));
    }

    // 溢出后继续 publish/pop：环形指针必须保持顺序（回归）。
    {
        BroadcastFanout<int> fanout(3);
        const auto id = fanout.subscribe();
        for (int i = 1; i <= 4; ++i) fanout.publish(i);  // 丢 1 -> 2,3,4
        int v = 0;
        CHECK(fanout.pop(id, v) && v == 2);
        fanout.publish(5);  // 期望 3,4,5
        CHECK(fanout.pop(id, v) && v == 3);
        CHECK(fanout.pop(id, v) && v == 4);
        CHECK(fanout.pop(id, v) && v == 5);
        CHECK(!fanout.pop(id, v));
        CHECK(fanout.droppedCount(id) == 1);
    }

    // 取消订阅后不再接收，且积压清理。
    {
        BroadcastFanout<int> fanout(4);
        const auto id = fanout.subscribe();
        fanout.publish(1);
        fanout.publish(2);
        CHECK(fanout.backlog(id) == 2);
        fanout.unsubscribe(id);
        CHECK(fanout.backlog(id) == 0);
        CHECK(fanout.subscriberCount() == 0);
        int v = 0;
        CHECK(!fanout.pop(id, v));
        fanout.publish(3);  // 无订阅者也不崩
    }

    // 无订阅者时 publish 是空操作。
    {
        BroadcastFanout<int> fanout(2);
        fanout.publish(1);
        CHECK(fanout.subscriberCount() == 0);
    }
}

}  // namespace

int main() {
    testProblem7();
    testProblem8();
    testProblem9();
    testProblem10();

    if (g_failed == 0) {
        std::cout << "All P7-P10 tests passed.\n";
        return 0;
    }
    std::cerr << g_failed << " test(s) failed.\n";
    return 1;
}
