#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace cpptest::reliable {

// ---------------------------------------------------------------------------
// 题目 17：可靠投递（ACK + 重传）
//
// 背景：P10 广播“满则丢最旧”，适用于行情这种最新值优先的场景；成交回报、
// 订单回报等关键消息一条都不能丢。本题设计可靠通道：发送侧保留未确认消息，
// 靠序号窗口 + ACK + 超时重传保证送达，接收侧幂等去重。
//
// 发送侧：
//   - send 分配单调递增 seq，入发送窗口；窗口满则拒绝（流控）；
//   - onAck 释放已确认消息（累计 ACK：移除 <= ackSeq 的全部消息）；
//   - tick 扫描超时未确认消息，产出待重发列表，由调用方重发。
// 接收侧：
//   - 按 seq 去重；乱序消息先缓存，空洞补齐后按序交付（复用 P6 补洞思想）。
//
// 持久化（可选）：关键消息落 WAL，进程重启后窗口与未确认消息可恢复；这里
// 只给出内存实现，持久化作为扩展点。
// ---------------------------------------------------------------------------

struct ReliableMsg {
    std::uint64_t seq = 0;
    std::string payload;
};

enum class DeliverResult : std::uint8_t { Delivered, Duplicate, Buffered };

class ReliableSender {
public:
    explicit ReliableSender(std::size_t windowSize) : m_windowSize(windowSize) {}

    // 入发送窗口，分配 seq；窗口满返回 false。返回分配到的 seq（0 表示失败）。
    std::uint64_t send(const std::string& payload) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_windowSize > 0 && m_entries.size() >= m_windowSize) {
            return 0;
        }
        const std::uint64_t seq = ++m_nextSeq;
        m_entries[seq] = Entry{payload, 0.0, 0};
        return seq;
    }

    // 累计 ACK：移除 <= ackSeq 的全部已确认消息。
    void onAck(std::uint64_t ackSeq) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_entries.begin(); it != m_entries.end(); ) {
            if (it->first <= ackSeq) {
                it = m_entries.erase(it);
            } else {
                ++it;
            }
        }
    }

    // 扫描超时未确认消息，填入 out 待重发列表；更新时间戳与重试次数。
    void tick(double nowSec, double timeoutSec, std::vector<ReliableMsg>& out) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& [seq, entry] : m_entries) {
            if (nowSec - entry.lastSendTime >= timeoutSec) {
                entry.lastSendTime = nowSec;
                ++entry.retries;
                out.push_back(ReliableMsg{seq, entry.payload});
            }
        }
    }

    std::size_t pendingCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_entries.size();
    }

private:
    struct Entry {
        std::string payload;
        double lastSendTime;
        int retries;
    };

    mutable std::mutex m_mutex;
    std::size_t m_windowSize;
    std::uint64_t m_nextSeq = 0;
    std::map<std::uint64_t, Entry> m_entries;
};

class ReliableReceiver {
public:
    // 处理一条消息：重复幂等忽略；乱序缓存；连续则按序交付。
    DeliverResult onMessage(const ReliableMsg& msg, std::vector<std::string>& delivered) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_delivered.count(msg.seq) != 0) {
            return DeliverResult::Duplicate;
        }
        if (msg.seq != m_nextExpected) {
            m_buffer[msg.seq] = msg.payload;
            return DeliverResult::Buffered;
        }

        deliver(msg, delivered);
        // 补齐后续连续空洞。
        auto it = m_buffer.begin();
        while (it != m_buffer.end() && it->first == m_nextExpected) {
            deliver(ReliableMsg{it->first, it->second}, delivered);
            it = m_buffer.erase(it);
        }
        return DeliverResult::Delivered;
    }

    std::uint64_t nextExpectedSeq() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_nextExpected;
    }

private:
    void deliver(const ReliableMsg& msg, std::vector<std::string>& delivered) {
        delivered.push_back(msg.payload);
        m_delivered.insert(msg.seq);
        m_nextExpected = msg.seq + 1;
    }

    mutable std::mutex m_mutex;
    std::uint64_t m_nextExpected = 1;
    std::unordered_set<std::uint64_t> m_delivered;
    std::map<std::uint64_t, std::string> m_buffer;
};

}  // namespace cpptest::reliable
