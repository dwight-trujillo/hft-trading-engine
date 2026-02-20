#pragma once

#include <atomic>
#include <chrono>
#include <unordered_map>
#include <limits>
#include "order/order_book.hpp"

namespace hft::risk {

struct RiskLimits {
    double max_position{10000.0};
    double max_loss_per_day{-50000.0};
    double max_order_size{1000.0};
    double max_exposure{1000000.0};
    uint64_t max_orders_per_second{100};
    uint64_t max_trades_per_second{50};
    double max_leverage{10.0};
    double max_drawdown{-10000.0};
};

struct RiskCheckResult {
    bool allowed{false};
    std::string reason;
    uint64_t check_time_ns{0};
};

class PositionManager {
public:
    struct Position {
        double quantity{0.0};
        double avg_price{0.0};
        double realized_pnl{0.0};
        double unrealized_pnl{0.0};
        double mark_price{0.0};
        uint64_t last_update_ns{0};
        
        [[nodiscard]] double notional() const noexcept {
            return std::abs(quantity * mark_price);
        }
        
        [[nodiscard]] double total_pnl() const noexcept {
            return realized_pnl + unrealized_pnl;
        }
    };
    
    void update_position(uint64_t instrument_id, double quantity, 
                        double price, bool is_buy) {
        std::unique_lock lock(mutex_);
        Position& pos = positions_[instrument_id];
        
        double prev_notional = pos.notional();
        double trade_notional = std::abs(quantity * price);
        
        if ((pos.quantity >= 0 && is_buy) || (pos.quantity <= 0 && !is_buy)) {
            // Increasing position
            pos.avg_price = ((pos.quantity * pos.avg_price) + 
                           (quantity * price)) / (pos.quantity + quantity);
            pos.quantity += is_buy ? quantity : -quantity;
        } else {
            // Reducing or reversing position
            double reduce_qty = std::min(std::abs(pos.quantity), quantity);
            double pnl = reduce_qty * (price - pos.avg_price) * 
                        (pos.quantity > 0 ? 1.0 : -1.0);
            
            pos.realized_pnl += pnl;
            pos.quantity += is_buy ? quantity : -quantity;
            
            if (std::abs(pos.quantity) > 1e-10) {
                pos.avg_price = price; // New average for remaining
            } else {
                pos.avg_price = 0.0;
            }
        }
        
        pos.last_update_ns = core::Timestamp::now_ns();
        
        // Update statistics
        total_realized_pnl_.fetch_add(pos.realized_pnl, std::memory_order_relaxed);
    }
    
    void update_mark_price(uint64_t instrument_id, double price) {
        std::shared_lock lock(mutex_);
        auto it = positions_.find(instrument_id);
        if (it != positions_.end()) {
            it->second.mark_price = price;
            it->second.unrealized_pnl = it->second.quantity * 
                                      (price - it->second.avg_price);
        }
    }
    
    [[nodiscard]] Position get_position(uint64_t instrument_id) const {
        std::shared_lock lock(mutex_);
        auto it = positions_.find(instrument_id);
        if (it != positions_.end()) {
            return it->second;
        }
        return Position{};
    }
    
    [[nodiscard]] double get_total_exposure() const {
        std::shared_lock lock(mutex_);
        double exposure = 0.0;
        for (const auto& [id, pos] : positions_) {
            exposure += pos.notional();
        }
        return exposure;
    }
    
    [[nodiscard]] double get_total_pnl() const {
        return total_realized_pnl_.load(std::memory_order_relaxed) + 
               get_unrealized_pnl();
    }
    
private:
    mutable std::shared_mutex mutex_;
    std::unordered_map<uint64_t, Position> positions_;
    std::atomic<double> total_realized_pnl_{0.0};
    
    [[nodiscard]] double get_unrealized_pnl() const {
        std::shared_lock lock(mutex_);
        double unrealized = 0.0;
        for (const auto& [id, pos] : positions_) {
            unrealized += pos.unrealized_pnl;
        }
        return unrealized;
    }
};

class RiskManager {
public:
    RiskManager(const RiskLimits& limits) 
        : limits_(limits), 
          daily_pnl_reset_time_(get_midnight_ns()) {}
    
    RiskCheckResult check_order(const order::Order& order, 
                               const PositionManager& positions) {
        RiskCheckResult result;
        uint64_t start_ns = core::Timestamp::now_ns();
        
        // 1. Position limit check
        auto current_pos = positions.get_position(order.instrument_id);
        double new_position = current_pos.quantity + 
            (order.side == order::OrderSide::BUY ? order.quantity : -order.quantity);
        
        if (std::abs(new_position) > limits_.max_position) {
            result.allowed = false;
            result.reason = "Exceeds position limit";
            goto done;
        }
        
        // 2. Order size check
        if (order.quantity > limits_.max_order_size) {
            result.allowed = false;
            result.reason = "Exceeds max order size";
            goto done;
        }
        
        // 3. Rate limit check
        if (!check_rate_limits()) {
            result.allowed = false;
            result.reason = "Rate limit exceeded";
            goto done;
        }
        
        // 4. Exposure limit check
        double current_exposure = positions.get_total_exposure();
        double order_notional = order.price * order.quantity;
        if (current_exposure + order_notional > limits_.max_exposure) {
            result.allowed = false;
            result.reason = "Exceeds max exposure";
            goto done;
        }
        
        // 5. Loss limit check
        reset_daily_pnl_if_needed();
        if (daily_pnl_ < limits_.max_loss_per_day) {
            result.allowed = false;
            result.reason = "Daily loss limit exceeded";
            goto done;
        }
        
        // 6. Drawdown check
        if (daily_pnl_ - daily_high_watermark_ < limits_.max_drawdown) {
            result.allowed = false;
            result.reason = "Max drawdown exceeded";
            goto done;
        }
        
        result.allowed = true;
        
    done:
        result.check_time_ns = core::Timestamp::now_ns() - start_ns;
        return result;
    }
    
    void record_order(const order::Order& order) {
        orders_this_second_.fetch_add(1, std::memory_order_relaxed);
    }
    
    void record_fill(const order::Order& order, double fill_price, 
                    double fill_pnl) {
        trades_this_second_.fetch_add(1, std::memory_order_relaxed);
        daily_pnl_.fetch_add(fill_pnl, std::memory_order_relaxed);
        
        // Update high watermark
        double current_pnl = daily_pnl_.load(std::memory_order_relaxed);
        double current_hwm = daily_high_watermark_.load(std::memory_order_relaxed);
        while (current_pnl > current_hwm) {
            if (daily_high_watermark_.compare_exchange_weak(
                current_hwm, current_pnl,
                std::memory_order_relaxed,
                std::memory_order_relaxed)) {
                break;
            }
        }
    }
    
    void reset_secondly_counters() {
        static auto last_reset = core::Timestamp::now_ns();
        auto now = core::Timestamp::now_ns();
        
        if (now - last_reset >= 1'000'000'000) { // 1 second
            orders_this_second_.store(0, std::memory_order_relaxed);
            trades_this_second_.store(0, std::memory_order_relaxed);
            last_reset = now;
        }
    }
    
private:
    RiskLimits limits_;
    std::atomic<double> daily_pnl_{0.0};
    std::atomic<double> daily_high_watermark_{0.0};
    std::atomic<uint64_t> orders_this_second_{0};
    std::atomic<uint64_t> trades_this_second_{0};
    uint64_t daily_pnl_reset_time_;
    
    [[nodiscard]] bool check_rate_limits() const noexcept {
        return orders_this_second_.load(std::memory_order_relaxed) < 
                   limits_.max_orders_per_second &&
               trades_this_second_.load(std::memory_order_relaxed) < 
                   limits_.max_trades_per_second;
    }
    
    void reset_daily_pnl_if_needed() {
        auto now = core::Timestamp::now_ns();
        if (now >= daily_pnl_reset_time_ + 24ULL * 60 * 60 * 1'000'000'000) {
            daily_pnl_.store(0.0, std::memory_order_relaxed);
            daily_high_watermark_.store(0.0, std::memory_order_relaxed);
            daily_pnl_reset_time_ = get_midnight_ns();
        }
    }
    
    [[nodiscard]] static uint64_t get_midnight_ns() noexcept {
        auto now = std::chrono::system_clock::now();
        auto today = std::chrono::floor<std::chrono::days>(now);
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            today.time_since_epoch()).count();
    }
};

} // namespace hft::risk