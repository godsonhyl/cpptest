#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "common/types.hpp"

namespace cpptest::dispatch::observer {

// ---------------------------------------------------------------------------
// 题目 3 的第二种实现：显式观察者接口 + 命名的成员函数适配器。
//
// 与 EventBus（dispatch.hpp）的区别：
//   - 不使用匿名 lambda，也不使用 std::function：每个订阅者的回调都是具名的类
//     （ModuleOrderRtnHandler），调用链一目了然；
//   - 模块之间仍然没有任何继承关系：ModuleX 只提供 onRtnOrder 成员函数，
//     适配器在分发器一侧包装它，模块自身不需要知道分发系统的存在；
//   - 新增 ModuleD：handlerList.add(&moduleD, &ModuleD::onRtnOrder)，Api 不变。
//
// 生命周期：订阅关系在初始化阶段建立；模块需在退订或进程退出前保持有效。
// ---------------------------------------------------------------------------

// 回调接口：分发器只依赖该接口，不知道模块的具体类型。
class OrderRtnHandler {
public:
    virtual ~OrderRtnHandler() = default;
    virtual void onOrderRtn(const OrderRtn& rtn) = 0;
};

// 适配器：把“模块指针 + 成员函数指针”包装成 OrderRtnHandler。
// 模块不需要继承它，也不需要包含分发系统的头文件。
template <typename Module>
class ModuleOrderRtnHandler final : public OrderRtnHandler {
public:
    ModuleOrderRtnHandler(Module* module, void (Module::*method)(const OrderRtn&))
        : m_module(module), m_method(method) {}

    void onOrderRtn(const OrderRtn& rtn) override {
        if (m_module != nullptr) {
            (m_module->*m_method)(rtn);
        }
    }

private:
    Module* m_module;
    void (Module::*m_method)(const OrderRtn&);
};

// 订阅者列表与分发：收到回报后依次调用所有订阅者。
class OrderRtnHandlerList {
public:
    using Token = std::uint64_t;

    // 订阅：传入模块指针和成员函数指针，返回订阅编号（用于退订）。
    template <typename Module>
    Token add(Module* module, void (Module::*method)(const OrderRtn&)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const Token token = m_nextToken++;
        Entry entry;
        entry.token = token;
        entry.alive = std::make_shared<std::atomic<bool>>(true);
        entry.handler = std::make_shared<ModuleOrderRtnHandler<Module>>(module, method);
        m_entries.push_back(std::move(entry));
        return token;
    }

    // 按订阅编号退订；编号不存在时忽略。
    // 退订时置 alive=false：已进入 dispatch 快照但尚未调用的回调不会再执行
    // （与 EventBus 的语义一致）。
    void remove(Token token) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (it->token == token) {
                it->alive->store(false, std::memory_order_release);
                m_entries.erase(it);
                return;
            }
        }
    }

    // 分发给所有订阅者。
    // 先在锁内拷贝一份处理函数快照，再在锁外调用，允许回调里继续 add/remove。
    void dispatch(const OrderRtn& rtn) const {
        std::vector<std::shared_ptr<OrderRtnHandler>> snapshot;
        std::vector<std::shared_ptr<std::atomic<bool>>> aliveFlags;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            snapshot.reserve(m_entries.size());
            aliveFlags.reserve(m_entries.size());
            for (const Entry& entry : m_entries) {
                snapshot.push_back(entry.handler);
                aliveFlags.push_back(entry.alive);
            }
        }
        for (std::size_t i = 0; i < snapshot.size(); ++i) {
            if (snapshot[i] != nullptr &&
                aliveFlags[i]->load(std::memory_order_acquire)) {
                snapshot[i]->onOrderRtn(rtn);
            }
        }
    }

private:
    struct Entry {
        Token token = 0;
        std::shared_ptr<std::atomic<bool>> alive;
        std::shared_ptr<OrderRtnHandler> handler;
    };

    mutable std::mutex m_mutex;
    Token m_nextToken = 1;
    std::vector<Entry> m_entries;
};

// 与市场通信的模块（第二种实现版）：onRtnOrder 只做分发。
class Api {
public:
    explicit Api(OrderRtnHandlerList& handlers) : m_handlers(handlers) {}

    // 从市场收到订单的回报
    void onRtnOrder(const OrderRtn& rtn) const { m_handlers.dispatch(rtn); }

private:
    OrderRtnHandlerList& m_handlers;
};

}  // namespace cpptest::dispatch::observer
