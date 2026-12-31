#include <atomic>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "p11_lockfree_queue/lockfree_ring_queue.hpp"
#include "p12_latest_cache/latest_quote_cache.hpp"
#include "p13_position_book/position_book.hpp"
#include "p14_recovery/session_recovery.hpp"
#include "p15_window_risk/window_stats_risk.hpp"
#include "p16_slicer/algo_slicer.hpp"
#include "p17_reliable/reliable_channel.hpp"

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

// ======================= Problem 11 =======================
void testProblem11() {
    // 单线程 FIFO + 满拒绝（DropNewest）。
    {
        lockfreeq::LockFreeRingQueue<int> q(4);
        CHECK(q.push(1));
        CHECK(q.push(2));
        CHECK(q.push(3));
        CHECK(q.push(4));
        CHECK(!q.push(5));  // 满，拒绝最新
        CHECK(q.droppedCount() == 1);

        int v = 0;
        CHECK(q.pop(v) && v == 1);
        CHECK(q.pop(v) && v == 2);
        CHECK(q.push(5));   // 有空位可入
        CHECK(q.pop(v) && v == 3);
        CHECK(q.pop(v) && v == 4);
        CHECK(q.pop(v) && v == 5);
        CHECK(!q.pop(v));   // 空
    }

    // 并发：4 生产者 + 4 消费者，成功入队的消息全部被取出且不重复。
    {
        lockfreeq::LockFreeRingQueue<int> q(4096);
        const int producers = 4;
        const int perProducer = 250;
        std::atomic<int> pushed{0};
        std::vector<std::vector<int>> consumed(producers);

        std::vector<std::thread> producerThreads;
        for (int t = 0; t < producers; ++t) {
            producerThreads.emplace_back([&, t] {
                for (int i = 0; i < perProducer; ++i) {
                    const int value = t * 10000 + i;
                    if (q.push(value)) ++pushed;
                }
            });
        }
        for (auto& w : producerThreads) w.join();

        std::vector<std::thread> consumerThreads;
        for (int t = 0; t < producers; ++t) {
            consumerThreads.emplace_back([&, t] {
                int v = 0;
                while (q.pop(v)) consumed[t].push_back(v);
            });
        }
        for (auto& w : consumerThreads) w.join();

        std::set<int> all;
        std::size_t total = 0;
        for (auto& c : consumed) {
            for (int v : c) {
                ++total;
                all.insert(v);
            }
        }
        CHECK(total == static_cast<std::size_t>(pushed.load()));
        CHECK(all.size() == total);  // 不重复
    }
}

// ======================= Problem 12 =======================
void testProblem12() {
    latest::LatestQuoteCache cache;
    latest::QuoteSnapshot out;
    CHECK(!cache.latest(out));  // 尚无快照

    latest::QuoteSnapshot s1;
    s1.instrument = "600000.SH";
    s1.bidPrice1 = 10.0;
    s1.askPrice1 = 10.1;
    cache.publish(s1);
    CHECK(cache.latest(out));
    CHECK(out.instrument == "600000.SH");
    CHECK(out.bidPrice1 == 10.0);

    latest::QuoteSnapshot s2 = s1;
    s2.askPrice1 = 10.5;
    cache.publish(s2);
    CHECK(cache.latest(out));
    CHECK(out.askPrice1 == 10.5);
    CHECK(out.bidPrice1 == 10.0);  // 未变字段保持
}

// ======================= Problem 13 =======================
void testProblem13() {
    position::PositionBook book;
    position::Position pos;

    // 买入 100 股 @10。
    position::Fill f1;
    f1.fillId = 1;
    f1.accountId = 1;
    f1.instrument = "600000.SH";
    f1.side = position::Side::Buy;
    f1.filledQty = 100;
    f1.price = 10.0;
    CHECK(book.applyFill(f1) == position::FillRejectReason::Ok);
    CHECK(book.positionOf(1, "600000.SH", pos));
    CHECK(pos.longQty == 100);
    CHECK(pos.availableLong == 0);  // T+1：当日不可卖
    CHECK(pos.avgCost == 10.0);

    // 重复成交幂等。
    CHECK(book.applyFill(f1) == position::FillRejectReason::DuplicateFill);

    // 再加仓 100 股 @12，成本加权 = (10*100 + 12*100)/200 = 11。
    position::Fill f2 = f1;
    f2.fillId = 2;
    f2.filledQty = 100;
    f2.price = 12.0;
    CHECK(book.applyFill(f2) == position::FillRejectReason::Ok);
    CHECK(book.positionOf(1, "600000.SH", pos));
    CHECK(pos.longQty == 200);
    CHECK(pos.avgCost == 11.0);

    // 未解锁直接卖出：可卖额度不足。
    position::Fill s1 = f1;
    s1.fillId = 3;
    s1.side = position::Side::Sell;
    s1.filledQty = 50;
    s1.price = 11.0;
    CHECK(book.applyFill(s1) == position::FillRejectReason::OverSell);

    // 次日解锁 200 股后可卖 50。
    book.unlockAvailable(1, "600000.SH", 200);
    CHECK(book.applyFill(s1) == position::FillRejectReason::Ok);
    CHECK(book.positionOf(1, "600000.SH", pos));
    CHECK(pos.longQty == 150);
    CHECK(pos.availableLong == 150);

    // 非法成交拒绝。
    position::Fill bad = f1;
    bad.fillId = 9;
    bad.filledQty = 0;
    CHECK(book.applyFill(bad) == position::FillRejectReason::InvalidQty);
    bad.filledQty = 10;
    bad.price = -1.0;
    CHECK(book.applyFill(bad) == position::FillRejectReason::InvalidPrice);

    CHECK(book.recordedFillCount() == 3);  // f1, f2, s1
}

// ======================= Problem 14 =======================
void testProblem14() {
    recovery::SessionRecovery sess;
    CHECK(sess.state() == recovery::LinkState::Disconnected);
    CHECK(!sess.acceptNewOrder());

    sess.onReconnected();
    CHECK(sess.state() == recovery::LinkState::Subscribing);
    CHECK(!sess.acceptNewOrder());

    sess.onSubscribed();
    CHECK(sess.state() == recovery::LinkState::Syncing);

    sess.onSnapshotApplied();
    CHECK(sess.state() == recovery::LinkState::Synced);
    CHECK(sess.acceptNewOrder());

    // 断线后恢复完成前拒新单。
    sess.onLinkDown();
    CHECK(!sess.acceptNewOrder());

    // 恢复中途失败回到 Reconnecting。
    sess.onReconnected();
    sess.onRecoveryFailed();
    CHECK(sess.state() == recovery::LinkState::Reconnecting);
    CHECK(!sess.acceptNewOrder());
}

// ======================= Problem 15 =======================
void testProblem15() {
    windowrisk::WindowStatsRisk risk;
    risk.setCancelRatioLimit(1, "", 0.5);  // 账户 1 全合约撤单率阈值 50%

    // t=0：3 笔委托，1 笔撤单。
    auto ev = [](std::uint64_t acc, const char* inst, windowrisk::EventType t,
                 double now) {
        windowrisk::OrderEvent e;
        e.accountId = acc;
        e.instrument = inst;
        e.type = t;
        e.nowSeconds = now;
        return e;
    };
    risk.record(ev(1, "", windowrisk::EventType::NewOrder, 0.0), 60.0);
    risk.record(ev(1, "", windowrisk::EventType::NewOrder, 0.0), 60.0);
    risk.record(ev(1, "", windowrisk::EventType::NewOrder, 0.0), 60.0);
    risk.record(ev(1, "", windowrisk::EventType::Cancel, 0.0), 60.0);

    const windowrisk::Counts c = risk.windowCounts(1, "", 60.0, 10.0);
    CHECK(c.newOrder == 3);
    CHECK(c.cancel == 1);
    CHECK(risk.cancelRatio(1, "", 60.0, 10.0) == 1.0 / 3.0);
    CHECK(!risk.isBreached(1, "", 60.0, 10.0));  // 33% < 50%

    // 再来 2 笔撤单：撤单 3 / 委托 3 = 100%，超阈值。
    risk.record(ev(1, "", windowrisk::EventType::Cancel, 5.0), 60.0);
    risk.record(ev(1, "", windowrisk::EventType::Cancel, 5.0), 60.0);
    CHECK(risk.isBreached(1, "", 60.0, 10.0));

    // 未配置阈值的账户默认不熔断。
    CHECK(!risk.isBreached(2, "", 60.0, 10.0));

    // 窗口外事件被清理：now=100，窗口 60，t=0 的事件已过期。
    const windowrisk::Counts old = risk.windowCounts(1, "", 60.0, 100.0);
    CHECK(old.newOrder == 0);
    CHECK(old.cancel == 0);
}

// ======================= Problem 16 =======================
void testProblem16() {
    slicer::AlgoSlicer slicer;
    slicer::ParentOrder parent;
    parent.parentId = 1;
    parent.instrument = "600000.SH";
    parent.side = slicer::Side::Buy;
    parent.totalQty = 100;
    parent.decisionPrice = 10.0;
    parent.algo = slicer::AlgoType::TWAP;
    parent.sliceCount = 4;
    slicer.plan(parent);

    CHECK(slicer.state() == slicer::AlgoState::Pending);
    CHECK(slicer.nextSliceQty() == 0);  // 未 start 不发片

    slicer.start();
    CHECK(slicer.state() == slicer::AlgoState::Slicing);
    CHECK(slicer.nextSliceQty() == 25);
    CHECK(slicer.nextSliceQty() == 25);

    slicer.pause();
    CHECK(slicer.nextSliceQty() == 0);  // 暂停不发片
    slicer.resume();
    CHECK(slicer.nextSliceQty() == 25);

    // 报告前三片成交。
    slicer.reportFill(101, 25, 10.1, 10.0);
    slicer.reportFill(102, 25, 10.2, 10.0);
    slicer.reportFill(103, 25, 10.1, 10.0);
    CHECK(slicer.filledQty() == 75);

    CHECK(slicer.nextSliceQty() == 25);  // 最后一片
    slicer.reportFill(104, 25, 10.3, 10.0);
    CHECK(slicer.state() == slicer::AlgoState::Completed);
    CHECK(slicer.filledQty() == 100);

    const auto& recs = slicer.slippageRecords();
    CHECK(recs.size() == 4);
    CHECK(std::abs(recs[0].slippage - 0.1) < 1e-9);
}

// ======================= Problem 17 =======================
void testProblem17() {
    reliable::ReliableSender sender(4);
    std::uint64_t s1 = sender.send("a");
    std::uint64_t s2 = sender.send("b");
    std::uint64_t s3 = sender.send("c");
    CHECK(s1 == 1 && s2 == 2 && s3 == 3);
    CHECK(sender.pendingCount() == 3);

    // 累计 ACK 到 2：释放 1、2，保留 3。
    sender.onAck(2);
    CHECK(sender.pendingCount() == 1);

    // 超时重传：seq 3 未确认。
    std::vector<reliable::ReliableMsg> retransmit;
    sender.tick(10.0, 1.0, retransmit);
    CHECK(retransmit.size() == 1);
    CHECK(retransmit[0].seq == 3);

    reliable::ReliableReceiver receiver;
    std::vector<std::string> delivered;
    // 乱序：2 先到缓冲，1 到后连续交付 1、2。
    CHECK(receiver.onMessage({2, "b"}, delivered) == reliable::DeliverResult::Buffered);
    CHECK(receiver.onMessage({1, "a"}, delivered) == reliable::DeliverResult::Delivered);
    CHECK(delivered.size() == 2);
    CHECK(delivered[0] == "a");
    CHECK(delivered[1] == "b");

    // 重复消息幂等。
    CHECK(receiver.onMessage({1, "a"}, delivered) == reliable::DeliverResult::Duplicate);
    CHECK(delivered.size() == 2);

    // 3 到达直接交付。
    CHECK(receiver.onMessage({3, "c"}, delivered) == reliable::DeliverResult::Delivered);
    CHECK(receiver.nextExpectedSeq() == 4);
}

}  // namespace

int main() {
    testProblem11();
    testProblem12();
    testProblem13();
    testProblem14();
    testProblem15();
    testProblem16();
    testProblem17();

    if (g_failed == 0) {
        std::cout << "All P11-P17 tests passed.\n";
        return 0;
    }
    std::cerr << g_failed << " test(s) failed.\n";
    return 1;
}
