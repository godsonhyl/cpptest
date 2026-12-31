#pragma once

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>

#include "common/utils.hpp"

namespace cpptest {

// ---------------------------------------------------------------------------
// 题目 1：不同券商行情处理
//
// 示例中的两家券商行情结构（原样保留）。
// ---------------------------------------------------------------------------
struct MarketDataA {
    char instrumentId[20];  // 股票代码
    double askPrice1;       // 申卖价一
    uint64_t askVolume1;    // 申卖量一
    double bidPrice1;       // 申买价一
    uint64_t bidVolume1;    // 申买量一
    double askPrice2;
    uint64_t askVolume2;
    double bidPrice2;
    uint64_t bidVolume2;
    double askPrice3;
    uint64_t askVolume3;
    double bidPrice3;
    uint64_t bidVolume3;
    double askPrice4;
    uint64_t askVolume4;
    double bidPrice4;
    uint64_t bidVolume4;
    double askPrice5;
    uint64_t askVolume5;
    double bidPrice5;
    uint64_t bidVolume5;
};

struct MarketDataB {
    std::string code;       // 股票代码
    double askPrice[5];     // 申卖价
    uint64_t askVolume[5];  // 申卖量
    double bidPrice[5];     // 申买价
    uint64_t bidVolume[5];  // 申买量
};

// ---------------------------------------------------------------------------
// 券商适配层：只描述“如何从某券商的行情结构里取到字段”，不拷贝行情。
// 新增券商 = 为它的类型增加一个 QuoteAccess 特化（放在该券商自己的头文件里），
// printMidPrice 以及其它通用算法、回调都不需要改。
// ---------------------------------------------------------------------------
namespace quote_access {

constexpr std::size_t kLevels = 5;  // 买卖五档

template <typename Quote>
struct QuoteAccess;  // 每个券商特化一次

template <typename Quote>
inline std::string_view symbol(const Quote& q) noexcept {
    return QuoteAccess<Quote>::symbol(q);
}

// level 为 0-based：0 表示一档（申买价一/申卖价一），4 表示五档。
template <typename Quote>
inline double bidPrice(const Quote& q, std::size_t level) noexcept {
    return QuoteAccess<Quote>::bidPrice(q, level);
}

template <typename Quote>
inline double askPrice(const Quote& q, std::size_t level) noexcept {
    return QuoteAccess<Quote>::askPrice(q, level);
}

template <typename Quote>
inline uint64_t bidVolume(const Quote& q, std::size_t level) noexcept {
    return QuoteAccess<Quote>::bidVolume(q, level);
}

template <typename Quote>
inline uint64_t askVolume(const Quote& q, std::size_t level) noexcept {
    return QuoteAccess<Quote>::askVolume(q, level);
}

// 券商 A：字段是散开的 askPrice1..5 / askVolume1..5，用成员指针表按档位索引。
template <>
struct QuoteAccess<MarketDataA> {
    static std::string_view symbol(const MarketDataA& q) noexcept {
        return toView(q.instrumentId);
    }

    static double bidPrice(const MarketDataA& q, std::size_t level) noexcept {
        static constexpr double MarketDataA::* kPrice[kLevels] = {
            &MarketDataA::bidPrice1, &MarketDataA::bidPrice2,
            &MarketDataA::bidPrice3, &MarketDataA::bidPrice4,
            &MarketDataA::bidPrice5};
        return q.*kPrice[level];
    }

    static double askPrice(const MarketDataA& q, std::size_t level) noexcept {
        static constexpr double MarketDataA::* kPrice[kLevels] = {
            &MarketDataA::askPrice1, &MarketDataA::askPrice2,
            &MarketDataA::askPrice3, &MarketDataA::askPrice4,
            &MarketDataA::askPrice5};
        return q.*kPrice[level];
    }

    static uint64_t bidVolume(const MarketDataA& q, std::size_t level) noexcept {
        static constexpr uint64_t MarketDataA::* kVolume[kLevels] = {
            &MarketDataA::bidVolume1, &MarketDataA::bidVolume2,
            &MarketDataA::bidVolume3, &MarketDataA::bidVolume4,
            &MarketDataA::bidVolume5};
        return q.*kVolume[level];
    }

    static uint64_t askVolume(const MarketDataA& q, std::size_t level) noexcept {
        static constexpr uint64_t MarketDataA::* kVolume[kLevels] = {
            &MarketDataA::askVolume1, &MarketDataA::askVolume2,
            &MarketDataA::askVolume3, &MarketDataA::askVolume4,
            &MarketDataA::askVolume5};
        return q.*kVolume[level];
    }
};

// 券商 B：字段本身就是数组，直接下标访问。
template <>
struct QuoteAccess<MarketDataB> {
    static std::string_view symbol(const MarketDataB& q) noexcept {
        return toView(q.code);
    }

    static double bidPrice(const MarketDataB& q, std::size_t level) noexcept {
        return q.bidPrice[level];
    }

    static double askPrice(const MarketDataB& q, std::size_t level) noexcept {
        return q.askPrice[level];
    }

    static uint64_t bidVolume(const MarketDataB& q, std::size_t level) noexcept {
        return q.bidVolume[level];
    }

    static uint64_t askVolume(const MarketDataB& q, std::size_t level) noexcept {
        return q.askVolume[level];
    }
};

}  // namespace quote_access

// ---------------------------------------------------------------------------
// printMidPrice：所有券商共用这一份实现。
//
// - 参数是完整的行情结构体（const&，不拷贝、不构造中间行情对象）；
// - 内部只通过 quote_access 的通用接口读取字段；
// - 模板在编译期按行情类型实例化，无虚函数、无堆分配，利于内联。
// ---------------------------------------------------------------------------
template <typename Quote>
void printMidPrice(const Quote& quote) {
    const double bid1 = quote_access::bidPrice(quote, 0);
    const double ask1 = quote_access::askPrice(quote, 0);
    const double midPrice = (bid1 + ask1) * 0.5;

    const std::string_view code = quote_access::symbol(quote);
    constexpr char kPrefix[] = "symbol:";
    constexpr char kSuffix[] = ",mid price:";
    constexpr std::size_t kHeadLen = sizeof(kPrefix) - 1 + sizeof(kSuffix) - 1;
    constexpr std::size_t kNumberRoom = 64;  // double 最短表示足够

    char buffer[128];
    const std::size_t codeLen =
        std::min(code.size(), sizeof(buffer) - kHeadLen - kNumberRoom - 1);

    char* p = buffer;
    std::memcpy(p, kPrefix, sizeof(kPrefix) - 1);
    p += sizeof(kPrefix) - 1;
    if (codeLen != 0) {
        std::memcpy(p, code.data(), codeLen);
    }
    p += codeLen;
    std::memcpy(p, kSuffix, sizeof(kSuffix) - 1);
    p += sizeof(kSuffix) - 1;

    const auto result = std::to_chars(p, buffer + sizeof(buffer), midPrice);
    if (result.ec == std::errc()) {
        p = result.ptr;
    } else {
        // 理论上不会发生（缓冲区足够大），兜底保证仍有输出。
        const int n = std::snprintf(p, static_cast<std::size_t>(buffer + sizeof(buffer) - p),
                                    "%.6f", midPrice);
        if (n > 0) p += n;
    }
    *p++ = '\n';
    std::cout.write(buffer, static_cast<std::streamsize>(p - buffer));
}

// 券商回调：每个券商只有这一行胶水代码，算法不重复。
inline void onQuoteA(const MarketDataA& quote) { printMidPrice(quote); }
inline void onQuoteB(const MarketDataB& quote) { printMidPrice(quote); }

// ---------------------------------------------------------------------------
// 可扩展性示例 1：新算法（一档量加权中间价），同样只写一份，对所有券商通用。
// ---------------------------------------------------------------------------
template <typename Quote>
double weightedMidPrice(const Quote& quote) noexcept {
    const double bidPrice = quote_access::bidPrice(quote, 0);
    const double askPrice = quote_access::askPrice(quote, 0);
    const double bidVolume = static_cast<double>(quote_access::bidVolume(quote, 0));
    const double askVolume = static_cast<double>(quote_access::askVolume(quote, 0));
    const double totalVolume = bidVolume + askVolume;
    if (totalVolume <= 0.0) {
        return (bidPrice + askPrice) * 0.5;
    }
    return (bidPrice * askVolume + askPrice * bidVolume) / totalVolume;
}

// ---------------------------------------------------------------------------
// 可扩展性示例 2：新券商（券商 C，字段命名完全不同）只新增一个 QuoteAccess
// 特化，printMidPrice / weightedMidPrice / 回调均无需改动。
// ---------------------------------------------------------------------------
struct MarketDataC {
    std::string symbol;
    double bid[5];
    double ask[5];
    uint64_t bidQty[5];
    uint64_t askQty[5];
};

namespace quote_access {
template <>
struct QuoteAccess<MarketDataC> {
    static std::string_view symbol(const MarketDataC& q) noexcept {
        return toView(q.symbol);
    }
    static double bidPrice(const MarketDataC& q, std::size_t level) noexcept {
        return q.bid[level];
    }
    static double askPrice(const MarketDataC& q, std::size_t level) noexcept {
        return q.ask[level];
    }
    static uint64_t bidVolume(const MarketDataC& q, std::size_t level) noexcept {
        return q.bidQty[level];
    }
    static uint64_t askVolume(const MarketDataC& q, std::size_t level) noexcept {
        return q.askQty[level];
    }
};
}  // namespace quote_access

inline void onQuoteC(const MarketDataC& quote) { printMidPrice(quote); }

}  // namespace cpptest
