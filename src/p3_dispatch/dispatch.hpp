#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <typeindex>
#include <utility>
#include <vector>

#include "common/types.hpp"

namespace cpptest::dispatch {

// ---------------------------------------------------------------------------
// 题目 3：回报分发
//
// 设计要点：
//   - 模块之间完全独立：不继承公共基类，只订阅自己关心的回调。
//   - Api 只依赖 EventBus（发布者），不知道具体有哪些模块；新增 ModuleD 只需在
//     初始化阶段调用一次 subscribe，不需要修改 Api。
//   - 同一进程内：直接函数调用，无进程间通信；EventBus 可以按事件类型分发，未来
//     增加其它回报类型（如成交回报）无需改动已有代码。
//   - 订阅关系在初始化阶段建立；publish 时先快照处理函数再调用，允许回调中退订。
// ---------------------------------------------------------------------------
class EventBus {
public:
    using Token = std::uint64_t;

    EventBus() = default;
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // 订阅某类型事件；返回可用于退订的 token。
    template <typename Event>
    Token subscribe(std::function<void(const Event&)> handler) {
        auto alive = std::make_shared<std::atomic<bool>>(true);
        Entry entry;
        entry.type = std::type_index(typeid(Event));
        entry.alive = alive;
        entry.invoke = [alive, h = std::move(handler)](const void* event) {
            if (alive->load(std::memory_order_acquire) && h) {
                h(*static_cast<const Event*>(event));
            }
        };

        std::lock_guard<std::mutex> lock(m_mutex);
        entry.token = m_nextToken++;
        m_entries.push_back(std::move(entry));
        return m_entries.back().token;
    }

    // 订阅成员函数的小辅助，避免手写 lambda。
    template <typename Event, typename T>
    Token subscribe(T* instance, void (T::*method)(const Event&)) {
        return subscribe<Event>([instance, method](const Event& event) {
            (instance->*method)(event);
        });
    }

    // 退订。
    void unsubscribe(Token token) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& entry : m_entries) {
            if (entry.token == token) {
                entry.alive->store(false, std::memory_order_release);
                break;
            }
        }
        m_entries.erase(
            std::remove_if(m_entries.begin(), m_entries.end(),
                           [token](const Entry& e) { return e.token == token; }),
            m_entries.end());
    }

    // 发布事件，同步分发给所有订阅者。
    template <typename Event>
    void publish(const Event& event) const {
        std::vector<std::function<void(const void*)>> handlers;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            const std::type_index type = std::type_index(typeid(Event));
            handlers.reserve(m_entries.size());
            for (const auto& entry : m_entries) {
                if (entry.type == type) {
                    handlers.push_back(entry.invoke);
                }
            }
        }
        // 不在持锁状态下回调，避免回调里 subscribe/unsubscribe/publish 死锁。
        for (const auto& handler : handlers) {
            handler(&event);
        }
    }

private:
    struct Entry {
        Token token = 0;
        std::type_index type = typeid(void);
        std::shared_ptr<std::atomic<bool>> alive;
        std::function<void(const void*)> invoke;
    };

    mutable std::mutex m_mutex;
    Token m_nextToken = 1;
    std::vector<Entry> m_entries;
};

// 订单回报分发器：Api 只依赖它，不依赖任何具体模块。
class OrderRtnDispatcher {
public:
    using Token = EventBus::Token;

    Token subscribe(std::function<void(const OrderRtn&)> handler) {
        return m_bus.subscribe<OrderRtn>(std::move(handler));
    }

    template <typename T>
    Token subscribe(T* instance, void (T::*method)(const OrderRtn&)) {
        return m_bus.subscribe<OrderRtn>(instance, method);
    }

    void unsubscribe(Token token) { m_bus.unsubscribe(token); }

    void dispatch(const OrderRtn& rtn) const { m_bus.publish(rtn); }

private:
    EventBus m_bus;
};

// 与市场通信的模块。onRtnOrder 只做分发，新增接收模块无需改动本类。
class Api {
public:
    explicit Api(OrderRtnDispatcher& dispatcher) : m_dispatcher(dispatcher) {}

    // 从市场收到订单的回报
    void onRtnOrder(const OrderRtn& rtn) const { m_dispatcher.dispatch(rtn); }

private:
    OrderRtnDispatcher& m_dispatcher;
};

}  // namespace cpptest::dispatch
