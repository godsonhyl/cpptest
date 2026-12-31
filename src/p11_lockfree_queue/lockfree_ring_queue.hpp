#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cpptest::lockfreeq {

// ---------------------------------------------------------------------------
// 题目 11：无锁环形队列（SPMC / MPMC）
//
// 背景：P9 的 BoundedQueue 用互斥量保护环形缓冲，热路径上多线程争用同一把锁
// 会成为瓶颈。本题给出无锁（lock-free）环形队列，支持：
//   - MPMC：多生产者、多消费者，头尾都用 CAS 抢占；
//   - SPMC：单生产者时 tail 无需 CAS（本实现的 MPMC 写法天然兼容，单写者下
//     tail 的 CAS 只有一个线程竞争，退化为原子写）。
//
// 方案（Dmitry Vyukov bounded MPMC queue）：
//   每个槽位带一个原子序列号 seq，用来判别槽位是“空可写 / 满可读 / 被占”，
//   避免单纯靠头尾指针产生的 ABA 问题：
//     - 写者在槽位 seq == pos 时写入，写完把 seq 置为 pos+1；
//     - 读者在槽位 seq == pos+1 时读出，读完把 seq 置为 pos+capacity。
//   数据先写、再发布槽位状态（release）；读者看到满状态后再读数据（acquire），
//   保证不会读到半更新的元素。
//
// 说明：无锁条件下 size 只能给出近似值（head/tail 读到的瞬间可能已被其他
// 线程推进），不提供精确 size。
// ---------------------------------------------------------------------------

template <typename T>
class LockFreeRingQueue {
public:
    explicit LockFreeRingQueue(std::size_t capacity)
        : m_capacity(powerOfTwo(capacity == 0 ? 1 : capacity)),
          m_mask(m_capacity - 1),
          m_slots(m_capacity) {
        for (std::size_t i = 0; i < m_capacity; ++i) {
            m_slots[i].seq.store(i, std::memory_order_relaxed);
        }
    }

    LockFreeRingQueue(const LockFreeRingQueue&) = delete;
    LockFreeRingQueue& operator=(const LockFreeRingQueue&) = delete;

    // 入队。队满返回 false（DropNewest 语义），不阻塞。
    bool push(const T& value) {
        Slot* slot = nullptr;
        std::size_t pos = 0;
        while (true) {
            pos = m_tail.load(std::memory_order_acquire);
            slot = &m_slots[pos & m_mask];
            const std::size_t seq = slot->seq.load(std::memory_order_acquire);
            const std::int64_t diff = static_cast<std::int64_t>(seq) -
                                      static_cast<std::int64_t>(pos);
            if (diff == 0) {
                // 槽位空，尝试抢占写入位。
                if (m_tail.compare_exchange_weak(pos, pos + 1,
                                                 std::memory_order_acquire,
                                                 std::memory_order_relaxed)) {
                    break;
                }
            } else if (diff < 0) {
                // 队满。
                m_droppedCount.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            // diff > 0：被其他生产者抢先，重试。
        }
        slot->data = value;
        slot->seq.store(pos + 1, std::memory_order_release);
        return true;
    }

    // 出队。队空返回 false，不阻塞。
    bool pop(T& out) {
        Slot* slot = nullptr;
        std::size_t pos = 0;
        while (true) {
            pos = m_head.load(std::memory_order_acquire);
            slot = &m_slots[pos & m_mask];
            const std::size_t seq = slot->seq.load(std::memory_order_acquire);
            const std::int64_t diff = static_cast<std::int64_t>(seq) -
                                      static_cast<std::int64_t>(pos + 1);
            if (diff == 0) {
                // 槽位满，尝试抢占读出位。
                if (m_head.compare_exchange_weak(pos, pos + 1,
                                                 std::memory_order_acquire,
                                                 std::memory_order_relaxed)) {
                    break;
                }
            } else if (diff < 0) {
                // 队空。
                return false;
            }
            // diff > 0：被其他消费者抢先，重试。
        }
        out = std::move(slot->data);
        slot->seq.store(pos + m_capacity, std::memory_order_release);
        return true;
    }

    // 近似大小（无锁下不保证精确，仅用于监控量级）。
    std::size_t approxSize() const {
        const std::size_t head = m_head.load(std::memory_order_relaxed);
        const std::size_t tail = m_tail.load(std::memory_order_relaxed);
        return tail >= head ? tail - head : 0;
    }

    std::size_t capacity() const noexcept { return m_capacity; }

    // 因队满被拒绝的元素总数（累计监控指标）。
    std::uint64_t droppedCount() const {
        return m_droppedCount.load(std::memory_order_relaxed);
    }

private:
    struct Slot {
        std::atomic<std::size_t> seq{0};
        T data{};
    };

    static std::size_t powerOfTwo(std::size_t v) {
        std::size_t p = 1;
        while (p < v) p <<= 1;
        return p;
    }

    const std::size_t m_capacity;
    const std::size_t m_mask;
    std::vector<Slot> m_slots;
    std::atomic<std::size_t> m_head{0};
    std::atomic<std::size_t> m_tail{0};
    std::atomic<std::uint64_t> m_droppedCount{0};
};

}  // namespace cpptest::lockfreeq
