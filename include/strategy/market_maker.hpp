#pragma once

#include <memory>
#include <vector>
#include <atomic>
#include "market/data_types.hpp"
#include "order/order_book.hpp"
#include "risk/risk_manager.hpp"

namespace hft::strategy {

struct MarketMakerConfig {
    double spread_target{0.0001};  // 1 basis point
    double position_target{0.0};   // Target position
    double max_position{100.0};    // Max position per side
    double hedge_threshold{10.0};  // Position to trigger hedge
    uint64_t quote_interval_ms{100}; // Quote update interval
    bool enable_anti_gaming{true}; // Anti-gaming protection
    double min_quote_size{1.0};    // Minimum quote size
    double max_quote_size{100.0};  // Maximum quote size
    double skew_factor{0.5};       // Position-based skew
};

class MarketMaker : public Strategy {
public:
    MarketMaker(uint64_t instrument_id, const MarketMakerConfig& config)
        : instrument_id_(instrument_id), 
          config_(config),
          position_manager_(std::make_unique<risk::PositionManager>()),
          risk_manager_(risk::RiskLimits{}) {
        
        // Initialize order books
        order_book_ = std::make_unique<order::OrderBook>(instrument_id);
    }
    
    void on_market_data(const market::MarketData& data) override {
        if (data.instrument_id != instrument_id_) {
            return;
        }
        
        // Update local order book
        update_order_book(data);
        
        // Update position mark price
        position_manager_->update_mark_price(instrument_id_, data.mid_price());
        
        // Check if we need to quote
        auto now = core::Timestamp::now_ns();
        if (now - last_quote_time_ >= config_.quote_interval_ms * 1'000'000) {
            generate_quotes();
            last_quote_time_ = now;
        }
        
        // Check hedging needs
        check_hedging();
    }
    
    void on_order_update(const order::Order& order) override {
        // Update our order tracking
        update_order_status(order);
        
        // Update position if filled
        if (order.status == order::OrderStatus::FILLED) {
            bool is_buy = order.side == order::OrderSide::BUY;
            position_manager_->update_position(
                instrument_id_, 
                order.filled_quantity,
                order.price,
                is_buy);
            
            // Record P&L
            record_pnl(order);
        }
        
        // If order was cancelled or rejected, we might need to replace it
        if (order.is_complete()) {
            active_orders_.erase(order.order_id);
            
            // Check if we need to replace this order
            if (should_replace_order(order)) {
                generate_replacement_order(order);
            }
        }
    }
    
    void on_timer() override {
        // Cancel stale quotes
        cancel_stale_quotes();
        
        // Update risk limits
        update_risk_parameters();
        
        // Log statistics
        log_statistics();
    }
    
    void start() override {
        running_ = true;
        logger_->info("MarketMaker started for instrument {}", instrument_id_);
    }
    
    void stop() override {
        running_ = false;
        cancel_all_orders();
        logger_->info("MarketMaker stopped for instrument {}", instrument_id_);
    }
    
    [[nodiscard]] double pnl() const override {
        return position_manager_->get_total_pnl();
    }
    
    [[nodiscard]] double sharpe_ratio() const override {
        if (returns_.size() < 2) {
            return 0.0;
        }
        
        double sum = 0.0;
        double sum_sq = 0.0;
        
        for (double ret : returns_) {
            sum += ret;
            sum_sq += ret * ret;
        }
        
        double mean = sum / returns_.size();
        double variance = (sum_sq / returns_.size()) - (mean * mean);
        double stddev = std::sqrt(std::max(variance, 0.0));
        
        if (stddev < 1e-10) {
            return 0.0;
        }
        
        return mean / stddev * std::sqrt(252.0); // Annualized
    }
    
private:
    uint64_t instrument_id_;
    MarketMakerConfig config_;
    std::atomic<bool> running_{false};
    
    std::unique_ptr<order::OrderBook> order_book_;
    std::unique_ptr<risk::PositionManager> position_manager_;
    risk::RiskManager risk_manager_;
    
    std::unordered_map<uint64_t, order::Order> active_orders_;
    std::vector<double> returns_;
    uint64_t last_quote_time_{0};
    
    std::shared_ptr<spdlog::logger> logger_{spdlog::get("hft")};
    
    void update_order_book(const market::MarketData& data) {
        // Update bid/ask levels based on market data
        // Implementation depends on exchange feed format
    }
    
    void generate_quotes() {
        if (!running_) return;
        
        auto [best_bid, best_ask] = order_book_->best_bid_ask();
        if (best_bid == 0.0 || best_ask == 0.0) {
            return; // No valid market
        }
        
        double mid = (best_bid + best_ask) * 0.5;
        double spread = best_ask - best_bid;
        
        // Calculate our quote prices with skew
        double position = position_manager_->get_position(instrument_id_).quantity;
        double skew = config_.skew_factor * (position / config_.max_position);
        
        double our_bid = mid - config_.spread_target * (1.0 - skew);
        double our_ask = mid + config_.spread_target * (1.0 + skew);
        
        // Ensure quotes are inside the market
        our_bid = std::min(our_bid, best_ask - 0.01);
        our_ask = std::max(our_ask, best_bid + 0.01);
        
        // Calculate quote sizes based on inventory
        double bid_size = calculate_quote_size(true, position);
        double ask_size = calculate_quote_size(false, position);
        
        // Place quotes if profitable
        if (our_bid < best_ask && our_ask > best_bid) {
            place_quote(order::OrderSide::BUY, our_bid, bid_size);
            place_quote(order::OrderSide::SELL, our_ask, ask_size);
        }
    }
    
    double calculate_quote_size(bool is_bid, double position) const {
        double base_size = config_.min_quote_size;
        
        // Adjust size based on inventory
        if (is_bid && position < 0) {
            // Want to buy to reduce short position
            base_size *= 2.0;
        } else if (!is_bid && position > 0) {
            // Want to sell to reduce long position
            base_size *= 2.0;
        }
        
        return std::min(base_size, config_.max_quote_size);
    }
    
    void place_quote(order::OrderSide side, double price, double size) {
        order::Order order{
            .instrument_id = instrument_id_,
            .side = side,
            .type = order::OrderType::LIMIT,
            .price = price,
            .quantity = static_cast<uint64_t>(size),
            .flags = 0
        };
        
        // Risk check
        auto risk_result = risk_manager_.check_order(order, *position_manager_);
        if (!risk_result.allowed) {
            logger_->warn("Quote rejected: {}", risk_result.reason);
            return;
        }
        
        // Submit order through callback
        if (order_callback_) {
            order_callback_(std::move(order));
            risk_manager_.record_order(order);
            
            // Track active order
            // Note: order_id will be assigned by OrderManager
            active_orders_[0] = order; // Placeholder, will be updated
        }
    }
    
    void check_hedging() {
        auto position = position_manager_->get_position(instrument_id_);
        
        if (std::abs(position.quantity) > config_.hedge_threshold) {
            // Need to hedge
            hedge_position(position.quantity);
        }
    }
    
    void hedge_position(double quantity) {
        order::OrderSide side = quantity > 0 ? order::OrderSide::SELL 
                                            : order::OrderSide::BUY;
        double hedge_qty = std::min(std::abs(quantity), config_.max_position);
        
        order::Order hedge_order{
            .instrument_id = instrument_id_,
            .side = side,
            .type = order::OrderType::MARKET,
            .quantity = static_cast<uint64_t>(hedge_qty),
            .flags = 0
        };
        
        if (order_callback_) {
            order_callback_(std::move(hedge_order));
        }
    }
    
    void update_order_status(const order::Order& order) {
        auto it = active_orders_.find(order.order_id);
        if (it != active_orders_.end()) {
            it->second = order;
        }
    }
    
    void record_pnl(const order::Order& order) {
        // Calculate and record P&L for this fill
        // This is simplified - real implementation would track cost basis
        
        double fill_value = order.price * order.filled_quantity;
        returns_.push_back(fill_value * 0.0001); // Simplified return
        
        // Keep returns buffer manageable
        if (returns_.size() > 10000) {
            returns_.erase(returns_.begin(), returns_.begin() + 5000);
        }
    }
    
    void cancel_stale_quotes() {
        uint64_t now = core::Timestamp::now_ns();
        uint64_t stale_threshold = config_.quote_interval_ms * 2 * 1'000'000;
        
        for (auto it = active_orders_.begin(); it != active_orders_.end(); ) {
            const auto& order = it->second;
            
            if (order.is_active() && 
                (now - order.last_update_ns) > stale_threshold) {
                // Cancel stale order
                if (cancel_callback_) {
                    cancel_callback_(order.order_id);
                }
                it = active_orders_.erase(it);
            } else {
                ++it;
            }
        }
    }
    
    void cancel_all_orders() {
        for (const auto& [id, order] : active_orders_) {
            if (order.is_active() && cancel_callback_) {
                cancel_callback_(order.order_id);
            }
        }
        active_orders_.clear();
    }
    
    bool should_replace_order(const order::Order& order) const {
        // Only replace if order was filled or cancelled (not rejected)
        return order.status == order::OrderStatus::FILLED ||
               order.status == order::OrderStatus::CANCELLED;
    }
    
    void generate_replacement_order(const order::Order& original) {
        // Generate a new quote to replace the filled/cancelled one
        generate_quotes();
    }
    
    void update_risk_parameters() {
        // Adjust risk parameters based on market conditions
        double volatility = calculate_volatility();
        double volume = order_book_->total_bid_volume() + 
                       order_book_->total_ask_volume();
        
        // Adjust spread based on volatility
        config_.spread_target = std::max(0.00005, volatility * 0.5);
        
        // Adjust position limits based on volume
        config_.max_position = std::min(1000.0, volume * 0.01);
    }
    
    double calculate_volatility() const {
        // Simplified volatility calculation
        if (returns_.size() < 2) {
            return 0.0001; // Default 1 bp
        }
        
        double sum = 0.0;
        double sum_sq = 0.0;
        
        for (double ret : returns_) {
            sum += ret;
            sum_sq += ret * ret;
        }
        
        double mean = sum / returns_.size();
        double variance = (sum_sq / returns_.size()) - (mean * mean);
        
        return std::sqrt(std::max(variance, 0.0));
    }
    
    void log_statistics() {
        static uint64_t last_log_time = 0;
        uint64_t now = core::Timestamp::now_ns();
        
        if (now - last_log_time >= 5'000'000'000) { // 5 seconds
            auto position = position_manager_->get_position(instrument_id_);
            
            logger_->info(
                "MarketMaker stats - PnL: {:.2f}, Position: {:.2f}, "
                "Active orders: {}, Sharpe: {:.2f}",
                pnl(), 
                position.quantity,
                active_orders_.size(),
                sharpe_ratio());
            
            last_log_time = now;
        }
    }
    
    // Callbacks
    std::function<void(order::Order&&)> order_callback_;
    std::function<void(uint64_t)> cancel_callback_;
};

} // namespace hft::strategy