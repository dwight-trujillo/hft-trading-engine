#pragma once

#include <cstdint>
#include <string>
#include <array>
#include <immintrin.h>

namespace hft::market {

enum class Exchange : uint8_t {
    NYSE = 0,
    NASDAQ,
    CME,
    ICE,
    BINANCE,
    COINBASE,
    KRAKEN,
    UNKNOWN
};

enum class MessageType : uint8_t {
    QUOTE = 0,
    TRADE,
    DEPTH,
    HEARTBEAT,
    SECURITY_STATUS,
    STATISTICS
};

#pragma pack(push, 1)
struct alignas(64) MarketData {
    uint64_t sequence;          // Monotonic sequence number
    uint64_t timestamp_ns;      // Nanosecond timestamp
    uint64_t instrument_id;     // Numeric instrument identifier
    Exchange exchange;          // Exchange identifier
    MessageType msg_type;       // Message type
    
    // Union for different message types
    union {
        struct {
            double bid_price;
            double ask_price;
            uint32_t bid_size;
            uint32_t ask_size;
            uint32_t bid_orders;
            uint32_t ask_orders;
        } quote;
        
        struct {
            double price;
            uint32_t size;
            uint64_t trade_id;
            bool aggressive_side; // true for buy, false for sell
        } trade;
        
        struct {
            std::array<double, 10> bid_prices;
            std::array<double, 10> ask_prices;
            std::array<uint32_t, 10> bid_sizes;
            std::array<uint32_t, 10> ask_sizes;
            uint8_t levels;
        } depth;
    } data;
    
    // Validation and utility methods
    [[nodiscard]] bool is_valid() const noexcept {
        return instrument_id != 0 && timestamp_ns != 0;
    }
    
    [[nodiscard]] double spread() const noexcept {
        if (msg_type == MessageType::QUOTE) {
            return data.quote.ask_price - data.quote.bid_price;
        }
        return 0.0;
    }
    
    [[nodiscard]] double mid_price() const noexcept {
        if (msg_type == MessageType::QUOTE) {
            return (data.quote.bid_price + data.quote.ask_price) * 0.5;
        }
        return 0.0;
    }
};
#pragma pack(pop)

// SIMD optimized price ladder
class PriceLadder {
    alignas(64) std::array<double, 1024> prices_;
    alignas(64) std::array<uint32_t, 1024> sizes_;
    double tick_size_;
    double min_price_;
    double max_price_;
    
public:
    PriceLadder(double tick_size, double min_price, double max_price)
        : tick_size_(tick_size), min_price_(min_price), max_price_(max_price) {
        const size_t levels = static_cast<size_t>((max_price - min_price) / tick_size);
        prices_.resize(levels);
        sizes_.resize(levels);
        
        // Initialize prices
        for (size_t i = 0; i < levels; ++i) {
            prices_[i] = min_price + i * tick_size;
        }
    }
    
    void update_bid(double price, uint32_t size) noexcept {
        size_t idx = price_to_index(price);
        if (idx < sizes_.size()) {
            sizes_[idx] = size;
        }
    }
    
    void update_ask(double price, uint32_t size) noexcept {
        size_t idx = price_to_index(price);
        if (idx < sizes_.size()) {
            sizes_[idx] = size;
        }
    }
    
    [[nodiscard]] double vwap_bid(double quantity) const noexcept {
        double total_cost = 0.0;
        double remaining = quantity;
        
        for (size_t i = 0; i < sizes_.size() && remaining > 0; ++i) {
            double available = static_cast<double>(sizes_[i]);
            double to_take = std::min(available, remaining);
            total_cost += prices_[i] * to_take;
            remaining -= to_take;
        }
        
        return remaining > 0 ? 0.0 : total_cost / quantity;
    }
    
private:
    [[nodiscard]] size_t price_to_index(double price) const noexcept {
        return static_cast<size_t>((price - min_price_) / tick_size_);
    }
};

} // namespace hft::market