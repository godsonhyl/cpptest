#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

#include "common/types.hpp"

namespace cpptest::strategy {

// ---------------------------------------------------------------------------
// 题目 4：回报触发
//
// 约束与分析：
//   - onMarketData 和 onRtnOrder 的代码（尤其是加锁方式）不能修改；
//   - onMarketData 持有 m_Lock 时调用 sendOrderInternal；onRtnOrder 会再次对
//     同一把 std::mutex 加锁（不可重入），所以 sendOrderInternal 内直接调用
//     onRtnOrder 必然死锁；
//   - 内部报单视为立即全部成交，必须自行触发回报；且内部/外部报单行为要完全
//     一致（状态维护、log 打印相同）。
//
// 方案：
//   1. 内部报单在 sendOrderInternal 里构造“全部成交”的 OrderRtn；
//   2. 不直接调用 onRtnOrder，而是把回报放入队列，由 Strategy 自己的后台线程
//      在 onMarketData 返回、m_Lock 释放之后调用 onRtnOrder；
//   3. 内部与外部回报最终走同一个 onRtnOrder，状态维护和日志天然只有一份，
//      行为完全一致；也不会在已持锁的线程上重入加锁。
//
// 为什么不采用其它方案：
//   - 直接把 m_Lock 换成 std::recursive_mutex：题目中的代码使用
//     std::unique_lock<std::mutex>，改锁类型需要修改 onMarketData/onRtnOrder，
//     不符合约束；
//   - 把回报处理逻辑复制一份、跳过加锁直接调用：内外两条路径实现容易分叉，
//     难以保证“行为完全一样”；
//   - 在析构时或下次 onMarketData 时才补发回报：触发时机不确定，策略状态可能
//     长时间与实际成交不一致。
// ---------------------------------------------------------------------------
class Strategy {
public:
    // m_orderInternal 仅在初始化时设置，之后不再改动。
    explicit Strategy(bool orderInternal) : m_orderInternal(orderInternal) {
        if (m_orderInternal) {
            m_worker = std::thread([this] { rtnWorkerLoop(); });
        }
    }

    virtual ~Strategy() {
        if (m_worker.joinable()) {
            {
                std::lock_guard<std::mutex> lock(m_queueMutex);
                m_stop = true;
            }
            m_queueCv.notify_all();
            m_worker.join();  // 退出前会把队列中剩余的回报处理完
        }
    }

    Strategy(const Strategy&) = delete;
    Strategy& operator=(const Strategy&) = delete;

    // -------------------- 题目给定：不能修改 --------------------
    // 收到行情
    void onMarketData(const MarketData& md) {
        std::unique_lock<std::mutex> lock(m_Lock);
        Order order;
        // 获取策略内部数据，并结合行情做一些计算
        // .......
        if (!buildOrder(md, order)) {
            return;
        }
        if (m_orderInternal) {
            sendOrderInternal(order);
        } else {
            sendOrderExternal(order);
        }
    }

    // 内部报单
    void sendOrderInternal(const Order& order) {
        // 报到内部程序
        // 内部程序立即撮合：认为订单已全部成交，构造回报。
        OrderRtn rtn{};
        setInstrument(rtn.instrumentId, sizeof(rtn.instrumentId), order.instrumentId);
        rtn.accountId = order.accountId;
        rtn.orderId = order.orderId;
        rtn.price = order.price;
        rtn.qty = order.qty;
        rtn.filledQty = order.qty;
        rtn.status = RtnStatus::Filled;

        // 此刻 m_Lock 正被 onMarketData 持有，不能直接调用会再次加锁的
        // onRtnOrder；交给后台线程，在本函数返回、onMarketData 释放锁后
        // 走与外部回报完全相同的 onRtnOrder 路径。
        enqueueReturn(rtn);
    }

    // 外部报单
    void sendOrderExternal(const Order& order) {
        if (m_sendExternal) {
            m_sendExternal(order);
        }
    }

    // 回报，反馈订单的状态，如成交或撤单
    void onRtnOrder(const OrderRtn& rtn) {
        std::unique_lock<std::mutex> lock(m_Lock);
        // 仓位更新，log打印，策略状态维护等
        // .......
        if (m_rtnHandler) {
            m_rtnHandler(rtn);
        }
    }
    // -----------------------------------------------------------

    // 以下为给 Strategy 添加的辅助接口（测试/接入用）。
    // 注意：setter 必须在第一次 onMarketData / 收到回报之前（初始化阶段）调用；
    // 内部报单模式下后台线程会读取 m_rtnHandler，运行期修改需由调用方自行同步。
    void setSignalBuilder(std::function<bool(const MarketData&, Order&)> fn) {
        m_signalBuilder = std::move(fn);
    }
    void setExternalSender(std::function<void(const Order&)> fn) {
        m_sendExternal = std::move(fn);
    }
    void setRtnHandler(std::function<void(const OrderRtn&)> fn) {
        m_rtnHandler = std::move(fn);
    }
    bool orderInternal() const noexcept { return m_orderInternal; }

private:
    static void setInstrument(char* dst, std::size_t dstSize, const char* src) {
        const std::size_t n = std::strlen(src);
        const std::size_t copyLen = n < dstSize - 1 ? n : dstSize - 1;
        std::memcpy(dst, src, copyLen);
        dst[copyLen] = '\0';
    }

    // 题目 onMarketData 中“计算结果产生报单”的占位逻辑。
    bool buildOrder(const MarketData& md, Order& order) {
        return m_signalBuilder && m_signalBuilder(md, order);
    }

    void enqueueReturn(const OrderRtn& rtn) {
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_pendingRtns.push_back(rtn);
        }
        m_queueCv.notify_one();
    }

    void rtnWorkerLoop() {
        for (;;) {
            OrderRtn rtn;
            {
                std::unique_lock<std::mutex> lock(m_queueMutex);
                m_queueCv.wait(lock, [this] {
                    return m_stop || !m_pendingRtns.empty();
                });
                if (m_pendingRtns.empty()) {
                    if (m_stop) {
                        return;
                    }
                    continue;
                }
                rtn = m_pendingRtns.front();
                m_pendingRtns.pop_front();
            }
            // 与外部回报线程走同一个入口；m_Lock 在 onMarketData 返回后可用。
            onRtnOrder(rtn);
        }
    }

private:
    std::mutex m_Lock;
    const bool m_orderInternal;

    // 内部回报队列与后台处理线程。
    std::mutex m_queueMutex;
    std::condition_variable m_queueCv;
    std::deque<OrderRtn> m_pendingRtns;
    bool m_stop = false;
    std::thread m_worker;

    // 业务/测试用回调。
    std::function<bool(const MarketData&, Order&)> m_signalBuilder;
    std::function<void(const Order&)> m_sendExternal;
    std::function<void(const OrderRtn&)> m_rtnHandler;
};

}  // namespace cpptest::strategy
