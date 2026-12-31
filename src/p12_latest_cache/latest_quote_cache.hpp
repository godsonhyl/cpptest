#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace cpptest::latest {

// ---------------------------------------------------------------------------
// 题目 12：最新行情无锁读缓存（Latest Value Cache）
//
// 背景：一个行情线程持续写最新快照，多个策略线程只读最新值。要求：
//   - 读路径不阻塞写线程，写线程也不被读者阻塞；
//   - 读者要么拿到一份完整快照，要么拿到上一份，不能读到写到一半的中间态；
//   - 单写多读，读路径不使用互斥量。
//
// 方案：seqlock（序号锁）。
//   写者：序号先 +1（奇数 = 写中），写完快照后再 +1（偶数 = 写完）。
//   读者：前后各读一次序号，若一致且为偶数，说明拷贝期间没有并发写；
//         若序号为奇数（写中）或前后不一致，重读。
//
// 备选方案（未在本文件实现）：双缓冲 + atomic<shared_ptr<const Snap>>，
//   写者更新非当前份后置换指针，读者持 shared_ptr 读取旧对象，靠引用计数
//   保证对象回收。写极少、读极多时 seqlock 更省；写频繁、读者重读开销敏感时
//   双缓冲更优。
//
// 注意：不能用“一个原子指针指向结构体再逐字段更新”——读者会读到字段间
// 不一致的快照。
// ---------------------------------------------------------------------------

struct QuoteSnapshot {
    std::string instrument;
    double bidPrice1 = 0.0;
    double askPrice1 = 0.0;
    std::uint64_t bidVolume1 = 0;
    std::uint64_t askVolume1 = 0;
};

class LatestQuoteCache {
public:
    // 写者（单线程）发布一份最新快照。
    void publish(const QuoteSnapshot& snap) {
        // 进入写中：序号变奇数。release 保证后续写序不被重排到此前。
        m_seq.fetch_add(1, std::memory_order_release);
        m_snap = snap;
        // 写完：序号变回偶数。
        m_seq.fetch_add(1, std::memory_order_release);
        m_valid.store(true, std::memory_order_release);
    }

    // 读者（多线程）读取最新完整快照。尚无快照时返回 false。
    bool latest(QuoteSnapshot& out) const {
        if (!m_valid.load(std::memory_order_acquire)) {
            return false;
        }
        std::uint64_t s1 = 0;
        std::uint64_t s2 = 0;
        do {
            s1 = m_seq.load(std::memory_order_acquire);
            if (s1 & 1U) {
                continue;  // 写者正在写，重读。
            }
            out = m_snap;  // 拷贝整份快照。
            s2 = m_seq.load(std::memory_order_acquire);
        } while (s1 != s2);  // 拷贝期间发生过写则重读。
        return true;
    }

private:
    QuoteSnapshot m_snap;
    std::atomic<std::uint64_t> m_seq{0};
    std::atomic<bool> m_valid{false};
};

}  // namespace cpptest::latest
