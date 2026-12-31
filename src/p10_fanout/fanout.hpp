#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace cpptest::fanout {

// ---------------------------------------------------------------------------
// 题目 10：慢消费者隔离的行情广播（每订阅者独立有界队列）
//
// 背景：一个行情线程要同时推给多个策略实例。有的策略消费快、有的慢。
// 如果直接同步调用每个订阅者，最慢的那个会拖慢行情线程和其他所有策略。
//
// 设计：
//   - Publisher 持有若干 SubscriberSlot；每个 slot 有独立的有界环形队列
//     （满了丢最旧，保留最新行情）；
//   - Publisher::publish 只做“非阻塞入队”，绝不等待消费者；
//   - 每个消费者在自己的线程里 drain，慢的消费者只会丢自己的旧数据，
//     不影响其它消费者，也不会让 Publisher 变慢；
//   - 每个 slot 记录 droppedCount，便于监控哪些订阅者跟不上；
//   - 退订后 slot 仍保留占位（id 不复用），订阅/退订通常只在初始化阶段发生；
//     长期反复订阅的场景可改用空闲链表复用 slot。
// ---------------------------------------------------------------------------

template <typename T>
class BroadcastFanout {
public:
    using SubscriberId = std::uint32_t;

    explicit BroadcastFanout(std::size_t perSubscriberCapacity)
        : m_capacity(perSubscriberCapacity == 0 ? 1 : perSubscriberCapacity) {}

    BroadcastFanout(const BroadcastFanout&) = delete;
    BroadcastFanout& operator=(const BroadcastFanout&) = delete;

    // 注册订阅者；返回订阅者编号。队列初始为空，编号从 1 开始且不复用。
    SubscriberId subscribe() {
        std::lock_guard<std::mutex> lock(m_mutex);
        const SubscriberId id = m_nextId++;
        m_slots.emplace_back(m_capacity);
        m_slots.back().id = id;
        return id;
    }

    // 取消订阅；其积压数据一并丢弃。
    void unsubscribe(SubscriberId id) {
        std::lock_guard<std::mutex> lock(m_mutex);
        Slot* slot = findSlot(id);
        if (slot != nullptr) {
            slot->active = false;
            slot->queue.clear();
        }
    }

    // 广播一条消息：对每个活跃订阅者非阻塞入队（满则丢该订阅者最旧的）。
    void publish(const T& value) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& slot : m_slots) {
            if (!slot.active) {
                continue;
            }
            // push 内部完成“满则覆盖最旧并计数”，这里不重复统计。
            slot.queue.push(value, slot.droppedCount);
        }
    }

    // 订阅者取走自己队列里的下一条消息；无数据返回 false。
    bool pop(SubscriberId id, T& out) {
        std::lock_guard<std::mutex> lock(m_mutex);
        Slot* slot = findSlot(id);
        if (slot == nullptr || !slot->active) {
            return false;
        }
        return slot->queue.pop(out);
    }

    // 订阅者当前积压条数。
    std::size_t backlog(SubscriberId id) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        const Slot* slot = findSlot(id);
        return slot == nullptr || !slot->active ? 0 : slot->queue.size();
    }

    // 该订阅者因队列溢出丢弃的条数（监控慢消费者）。
    std::uint64_t droppedCount(SubscriberId id) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        const Slot* slot = findSlot(id);
        return slot == nullptr ? 0 : slot->droppedCount;
    }

    // 当前活跃订阅者数量。
    std::size_t subscriberCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::size_t count = 0;
        for (const auto& slot : m_slots) {
            if (slot.active) ++count;
        }
        return count;
    }

private:
    // 每个订阅者独立的有界环形队列（这里内嵌简化实现，避免依赖队列头文件）。
    // 调用方（publish）已持有 m_mutex，这里不再加锁。
    class Ring {
    public:
        explicit Ring(std::size_t capacity) : m_capacity(capacity), m_data(capacity) {}

        // 入队；队满时覆盖最旧元素并累加调用方传入的丢弃计数。
        void push(const T& value, std::uint64_t& droppedCount) {
            if (m_size == m_capacity) {
                // 满时 m_tail == m_head，都指向最旧元素：覆盖并头尾一起前移。
                m_data[m_tail] = value;
                m_tail = (m_tail + 1) % m_capacity;
                m_head = (m_head + 1) % m_capacity;
                ++droppedCount;
                return;
            }
            m_data[m_tail] = value;
            m_tail = (m_tail + 1) % m_capacity;
            ++m_size;
        }

        bool pop(T& out) {
            if (m_size == 0) return false;
            out = std::move(m_data[m_head]);
            m_head = (m_head + 1) % m_capacity;
            --m_size;
            return true;
        }

        void clear() { m_head = m_tail = m_size = 0; }
        std::size_t size() const noexcept { return m_size; }
        std::size_t capacity() const noexcept { return m_capacity; }

    private:
        std::size_t m_capacity;
        std::vector<T> m_data;
        std::size_t m_head = 0;  // 最旧元素位置
        std::size_t m_tail = 0;  // 下一个写入位置
        std::size_t m_size = 0;
    };

    struct Slot {
        explicit Slot(std::size_t capacity) : queue(capacity) {}
        SubscriberId id = 0;
        bool active = true;
        Ring queue;
        std::uint64_t droppedCount = 0;
    };

    Slot* findSlot(SubscriberId id) {
        for (auto& slot : m_slots) {
            if (slot.id == id) return &slot;
        }
        return nullptr;
    }
    const Slot* findSlot(SubscriberId id) const {
        for (const auto& slot : m_slots) {
            if (slot.id == id) return &slot;
        }
        return nullptr;
    }

    mutable std::mutex m_mutex;
    std::size_t m_capacity;
    std::vector<Slot> m_slots;
    SubscriberId m_nextId = 1;
};

}  // namespace cpptest::fanout
