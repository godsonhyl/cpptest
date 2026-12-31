#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace cpptest::queue {

// ---------------------------------------------------------------------------
// 题目 9：行情/回报有界队列（背压：慢消费者隔离）
//
// 背景：行情与回报流量大、突发高。消费慢时不能无限堆积内存，也不能阻塞
// 生产者（避免一个慢模块拖垮整个行情链路）。
//
// 策略对比：
//   - 阻塞队列：背压直接传给生产者，快策略也会被慢消费者拖慢；
//   - 无界队列：内存无限增长，最终 OOM；
//   - 覆盖最旧（本实现）：满了丢最旧的一条，保留最新数据——
//     行情/回报关心的是“最新状态”，慢消费者丢旧值是可接受的；
//   - 丢弃最新：满了直接拒绝新数据，适合点位数据不可丢的场景。
//
// 实现要点：有界环形缓冲区 + 互斥量；提供 dropOldest 和 dropNewest 两种
// 模式；用统计数据呈现“背压发生了多少次”，便于监控。
// ---------------------------------------------------------------------------

template <typename T>
class BoundedQueue {
public:
    enum class OverflowPolicy {
        DropOldest,  // 满时丢弃最旧的元素（保留最新）
        DropNewest,  // 满时拒绝新元素
    };

    BoundedQueue(std::size_t capacity, OverflowPolicy policy = OverflowPolicy::DropOldest)
        : m_capacity(capacity == 0 ? 1 : capacity), m_policy(policy), m_ring(m_capacity) {}

    BoundedQueue(const BoundedQueue&) = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;

    // 入队。返回 true 表示元素被接收（可能同时丢弃了一条最旧元素），
    // 返回 false 表示因 DropNewest 策略被拒绝。
    bool push(const T& value) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_size == m_capacity) {
            ++m_droppedCount;
            if (m_policy == OverflowPolicy::DropNewest) {
                return false;
            }
            // DropOldest：满时 m_tail == m_head，都指向最旧元素。
            // 覆盖它，头尾一起前移，保持“head 最旧、tail 下一写入位”。
            m_ring[m_tail] = value;
            m_tail = (m_tail + 1) % m_capacity;
            m_head = (m_head + 1) % m_capacity;
            return true;
        }
        m_ring[m_tail] = value;
        m_tail = (m_tail + 1) % m_capacity;
        ++m_size;
        return true;
    }

    // 出队。队列空时返回 false。
    bool pop(T& out) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_size == 0) {
            return false;
        }
        out = std::move(m_ring[m_head]);
        m_head = (m_head + 1) % m_capacity;
        --m_size;
        return true;
    }

    // 查看队首（不弹出）。
    bool peek(T& out) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_size == 0) {
            return false;
        }
        out = m_ring[m_head];
        return true;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_size;
    }
    std::size_t capacity() const noexcept { return m_capacity; }
    bool empty() const { return size() == 0; }

    // 因溢出丢弃的元素总数（累计监控指标，clear() 不清零）。
    uint64_t droppedCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_droppedCount;
    }

    // 清空队列（保留容量；droppedCount 为累计计数，不清零）。
    void clear() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_head = 0;
        m_tail = 0;
        m_size = 0;
    }

private:
    mutable std::mutex m_mutex;
    const std::size_t m_capacity;
    const OverflowPolicy m_policy;
    std::vector<T> m_ring;
    std::size_t m_head = 0;  // 下一个弹出位置
    std::size_t m_tail = 0;  // 下一个写入位置
    std::size_t m_size = 0;
    uint64_t m_droppedCount = 0;
};

}  // namespace cpptest::queue
