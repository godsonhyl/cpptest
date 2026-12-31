#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "p5_reservation/reservation_risk.hpp"
#include "p6_state/order_state.hpp"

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
using namespace cpptest::reservation;
using namespace cpptest::rtn;

Order make(Order& order, const char* instrument, uint64_t account,
           double price, int32_t qty) {
    order = Order{};
    const std::size_t n = std::strlen(instrument);
    const std::size_t len = n < sizeof(order.instrumentId) - 1
                                ? n
                                : sizeof(order.instrumentId) - 1;
    std::memcpy(order.instrumentId, instrument, len);
    order.instrumentId[len] = '\0';
    order.accountId = account;
    order.price = price;
    order.qty = qty;
    return order;
}

// ======================= Problem 5 =======================
void testProblem5() {
    // 基本限额：总敞口 1000，单票 400。
    {
        ReservationRisk risk;
        AccountLimits limits;
        limits.totalNotionalLimit = 1000.0;
        limits.singleInstrumentNotionalLimit = 400.0;
        risk.setLimits(1, limits);

        Order order;
        make(order, "600000.SH", 1, 10.0, 10);  // 100
        const Reservation r1 = risk.tryReserve(order);
        CHECK(r1.valid());
        CHECK(risk.usedNotional(1, "600000.SH") == 0.0);
        CHECK(risk.reservedNotional(1, "600000.SH") == 100.0);
        CHECK(risk.totalReservedNotional(1) == 100.0);

        // 单票上限 400：再来 300 通过（100+300=400），再来 1 拒绝。
        make(order, "600000.SH", 1, 10.0, 30);
        const Reservation r2 = risk.tryReserve(order);
        CHECK(r2.valid());
        make(order, "600000.SH", 1, 10.0, 1);
        CHECK(!risk.tryReserve(order).valid());

        // 总敞口 1000：换一只票不共享单票额度，但总敞口 400 已占 -> 还能用 600。
        // 为单独验证总敞口，另建账户 2：只设总限额 1000。
        AccountLimits totalOnly;
        totalOnly.totalNotionalLimit = 1000.0;
        risk.setLimits(2, totalOnly);
        make(order, "000001.SZ", 2, 10.0, 60);  // 600 <= 1000
        const Reservation r3 = risk.tryReserve(order);
        CHECK(r3.valid());
        make(order, "000001.SZ", 2, 10.0, 41);  // 600+410=1010 > 1000
        CHECK(!risk.tryReserve(order).valid());
        make(order, "000001.SZ", 2, 10.0, 40);  // 600+400=1000 == 1000 通过
        CHECK(risk.tryReserve(order).valid());

        // 回到账户 1：单票 400 已满，同票加 1 股被拒。
        make(order, "600000.SH", 1, 10.0, 1);
        CHECK(!risk.tryReserve(order).valid());

        // 部分成交：100 的预约成交 40，剩余 60 释放后额度可用。
        CHECK(risk.onFilled(r1, 40.0));
        CHECK(risk.usedNotional(1, "600000.SH") == 40.0);
        CHECK(risk.reservedNotional(1, "600000.SH") == 360.0);
        CHECK(!risk.onFilled(r1, 100.0));  // 超过预约剩余 60，拒绝
        CHECK(risk.onFilled(r1, 60.0));
        CHECK(risk.reservedNotional(1, "600000.SH") == 300.0);
        CHECK(!risk.onFilled(r1, 1.0));  // 已用完凭证，幂等

        // 撤单/拒单：释放剩余预约。
        make(order, "600000.SH", 1, 10.0, 30);
        CHECK(risk.release(r2));
        CHECK(risk.reservedNotional(1, "600000.SH") == 0.0);
        CHECK(!risk.release(r2));  // 重复释放无效

        // 伪造/猜测凭证：凭证 token 随机生成，顺序猜测无效，不能释放别人的预约。
        {
            make(order, "600000.SH", 1, 10.0, 1);  // 单票 400 已满，这里改用账户 9 验证
            ReservationRisk fresh;
            AccountLimits lim;
            lim.totalNotionalLimit = 1000.0;
            fresh.setLimits(1, lim);
            Order o;
            make(o, "600000.SH", 1, 10.0, 10);  // 100
            const Reservation a = fresh.tryReserve(o);
            const Reservation b = fresh.tryReserve(o);
            CHECK(a.valid() && b.valid());
            CHECK(a.token != b.token);
            Reservation guessed{2, 1};  // 旧实现的顺序 id=2 猜测
            CHECK(!fresh.release(guessed));
            CHECK(!fresh.onFilled(guessed, 10.0));
            CHECK(fresh.pendingReservations(1) == 2);
            CHECK(fresh.totalReservedNotional(1) == 200.0);
            // 伪造 accountId 指向别的账户同样无效。
            Reservation otherAccount{a.token, 2};
            CHECK(!fresh.release(otherAccount));
            CHECK(fresh.pendingReservations(1) == 2);
        }

        // 未配置限额的账户默认放行。
        make(order, "600000.SH", 9, 100.0, 10000);
        CHECK(risk.tryReserve(order).valid());

        // 非法报单直接拒绝。
        make(order, "600000.SH", 1, 0.0, 10);
        CHECK(!risk.tryReserve(order).valid());
        make(order, "600000.SH", 1, 10.0, 0);
        CHECK(!risk.tryReserve(order).valid());
    }

    // 并发：8 个线程对同一账户各抢 100 额度，总额度 400，只能有 4 个成功。
    {
        ReservationRisk risk;
        AccountLimits limits;
        limits.totalNotionalLimit = 400.0;
        risk.setLimits(1, limits);

        std::atomic<int> success{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&] {
                Order order;
                make(order, "600000.SH", 1, 10.0, 10);  // 100
                if (risk.tryReserve(order).valid()) {
                    ++success;
                }
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        CHECK(success.load() == 4);
        CHECK(risk.totalReservedNotional(1) == 400.0);
    }
}

// ======================= Problem 6 =======================
OrderRtn rtnOf(uint64_t orderId, uint64_t seq, RtnStatus status,
               int32_t qty, int32_t filledQty) {
    OrderRtn rtn;
    rtn.orderId = orderId;
    rtn.seq = seq;
    rtn.status = status;
    rtn.qty = qty;
    rtn.filledQty = filledQty;
    return rtn;
}

void testProblem6() {
    // 正常流转：New -> PartiallyFilled -> Filled。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(1, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.onReturn(rtnOf(1, 2, RtnStatus::PartiallyFilled, 100, 30)) ==
              ProcessResult::Applied);
        CHECK(tracker.onReturn(rtnOf(1, 3, RtnStatus::Filled, 100, 100)) ==
              ProcessResult::Applied);

        const OrderStatus st = tracker.status(1);
        CHECK(st.known);
        CHECK(st.state == OrderState::Filled);
        CHECK(st.filledQty == 100);
        CHECK(st.lastAppliedSeq == 3);
    }

    // 重复回报幂等。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(2, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.onReturn(rtnOf(2, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::DuplicateIgnored);
        CHECK(tracker.onReturn(rtnOf(2, 2, RtnStatus::PartiallyFilled, 100, 20)) ==
              ProcessResult::Applied);
        CHECK(tracker.onReturn(rtnOf(2, 2, RtnStatus::PartiallyFilled, 100, 20)) ==
              ProcessResult::DuplicateIgnored);
        CHECK(tracker.status(2).filledQty == 20);
    }

    // 乱序：seq 2 先到缓存，seq 1 到达后按序应用。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(3, 2, RtnStatus::PartiallyFilled, 100, 30)) ==
              ProcessResult::OutOfOrderBuffered);
        CHECK(tracker.bufferedCount(3) == 1);
        CHECK(!tracker.status(3).known);

        CHECK(tracker.onReturn(rtnOf(3, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        const OrderStatus st = tracker.status(3);
        CHECK(st.state == OrderState::PartiallyFilled);
        CHECK(st.filledQty == 30);
        CHECK(st.lastAppliedSeq == 2);
        CHECK(tracker.bufferedCount(3) == 0);
    }

    // 乱序多级补洞：3 先到、2 后到、1 最后到。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(4, 3, RtnStatus::Filled, 100, 100)) ==
              ProcessResult::OutOfOrderBuffered);
        CHECK(tracker.onReturn(rtnOf(4, 2, RtnStatus::PartiallyFilled, 100, 50)) ==
              ProcessResult::OutOfOrderBuffered);
        CHECK(tracker.onReturn(rtnOf(4, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.status(4).state == OrderState::Filled);
        CHECK(tracker.status(4).filledQty == 100);
        CHECK(tracker.bufferedCount(4) == 0);
    }

    // 撤单请求先于首条回报到达：首条 New 不能清掉 cancelPending。
    {
        OrderTracker tracker;
        tracker.requestCancel(55);
        CHECK(tracker.onReturn(rtnOf(55, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.status(55).known);
        CHECK(tracker.status(55).cancelPending);  // 必须在 New 后仍保持挂起
        CHECK(tracker.onReturn(rtnOf(55, 2, RtnStatus::Canceled, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.status(55).state == OrderState::Canceled);
        CHECK(tracker.status(55).cancelPending == false);
    }

    // 撤单与成交竞态：撤单请求先发，先到 Filled，后到 Canceled 被拒。
    {
        OrderTracker tracker;
        tracker.requestCancel(5);
        CHECK(tracker.onReturn(rtnOf(5, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.status(5).cancelPending);  // New 不清除撤单挂起
        CHECK(tracker.onReturn(rtnOf(5, 2, RtnStatus::Filled, 100, 100)) ==
              ProcessResult::Applied);
        CHECK(tracker.status(5).cancelPending == false);
        // 终态之后的 Canceled：状态不变（按序号应用但迁移被拒）。
        CHECK(tracker.onReturn(rtnOf(5, 3, RtnStatus::Canceled, 100, 100)) ==
              ProcessResult::InvalidTransition);
        CHECK(tracker.status(5).state == OrderState::Filled);
    }

    // 部分成交后撤单合法，保留已成交数量。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(6, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.onReturn(rtnOf(6, 2, RtnStatus::PartiallyFilled, 100, 40)) ==
              ProcessResult::Applied);
        CHECK(tracker.onReturn(rtnOf(6, 3, RtnStatus::Canceled, 100, 40)) ==
              ProcessResult::Applied);
        const OrderStatus st = tracker.status(6);
        CHECK(st.state == OrderState::Canceled);
        CHECK(st.filledQty == 40);
    }

    // 撤单被拒：订单保持有效，解除撤单挂起。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(7, 1, RtnStatus::New, 100, 0)) ==
              ProcessResult::Applied);
        tracker.requestCancel(7);
        CHECK(tracker.status(7).cancelPending);
        CHECK(tracker.onReturn(rtnOf(7, 2, RtnStatus::CancelRejected, 100, 0)) ==
              ProcessResult::Applied);
        CHECK(tracker.status(7).state == OrderState::New);
        CHECK(tracker.status(7).cancelPending == false);
        // 之后仍可正常成交。
        CHECK(tracker.onReturn(rtnOf(7, 3, RtnStatus::Filled, 100, 100)) ==
              ProcessResult::Applied);
        CHECK(tracker.status(7).state == OrderState::Filled);
    }

    // 非法报文：成交量回退、成交量超过委托量、seq 为 0。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(8, 1, RtnStatus::PartiallyFilled, 100, 50)) ==
              ProcessResult::Applied);
        CHECK(tracker.onReturn(rtnOf(8, 2, RtnStatus::PartiallyFilled, 100, 30)) ==
              ProcessResult::InvalidTransition);
        CHECK(tracker.status(8).filledQty == 50);

        // 委托数量在订单生命周期内不允许变化（序号 2 已被上一次非法迁移消费，用 seq 3）。
        CHECK(tracker.onReturn(rtnOf(8, 3, RtnStatus::PartiallyFilled, 200, 60)) ==
              ProcessResult::InvalidTransition);
        CHECK(tracker.status(8).qty == 100);
        CHECK(tracker.status(8).filledQty == 50);
        CHECK(tracker.status(8).lastAppliedSeq == 3);  // 非法迁移仍消费该 seq

        CHECK(tracker.onReturn(rtnOf(9, 1, RtnStatus::New, 100, 101)) ==
              ProcessResult::InvalidMessage);
        CHECK(tracker.onReturn(rtnOf(9, 0, RtnStatus::New, 100, 0)) ==
              ProcessResult::InvalidMessage);
    }

    // forget 回收终态订单，trackedOrderCount 可观测。
    {
        OrderTracker tracker;
        CHECK(tracker.onReturn(rtnOf(60, 1, RtnStatus::Filled, 100, 100)) ==
              ProcessResult::Applied);
        CHECK(tracker.trackedOrderCount() == 1);
        CHECK(tracker.forget(60));
        CHECK(tracker.trackedOrderCount() == 0);
        CHECK(!tracker.status(60).known);
        CHECK(!tracker.forget(60));
    }

    // 并发回报：多线程乱序/重复投递同一订单，最终状态一致。
    {
        OrderTracker tracker;
        const int threads = 4;
        std::vector<std::thread> workers;
        for (int t = 0; t < threads; ++t) {
            workers.emplace_back([&tracker, t] {
                for (uint64_t s = 1; s <= 50; ++s) {
                    if ((s + t) % 3 != 0) {
                        continue;  // 交错的子集，制造乱序与重复
                    }
                    tracker.onReturn(rtnOf(10, s, RtnStatus::PartiallyFilled,
                                           100, 0));
                    tracker.onReturn(rtnOf(10, s, RtnStatus::PartiallyFilled,
                                           100, 0));
                }
            });
        }
        for (auto& w : workers) {
            w.join();
        }
        // 每个 seq 都被至少一个线程投递过，因此最终应连续应用到 50。
        const OrderStatus st = tracker.status(10);
        CHECK(st.lastAppliedSeq == 50);
        CHECK(st.known);
        CHECK(st.state == OrderState::PartiallyFilled);
    }
}

}  // namespace

int main() {
    testProblem5();
    testProblem6();

    if (g_failed == 0) {
        std::cout << "All P5/P6 tests passed.\n";
        return 0;
    }
    std::cerr << g_failed << " test(s) failed.\n";
    return 1;
}
