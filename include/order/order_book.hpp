#pragma once

#include <memory>
#include <vector>
#include <map>
#include <shared_mutex>
#include <optional>
#include "market/data_types.hpp"

namespace hft::order {

enum class OrderSide : uint8_t { BUY = 0, SELL = 1 };
enum class OrderType : uint8_t { MARKET = 0, LIMIT = 1, IOC = 2, FOK = 3 };
enum class OrderStatus : uint8_t { 
    NEW = 0, 
    PARTIAL = 1, 
    FILLED = 2, 
    CANCELLED = 3, 
    REJECTED = 4 
};

#pragma pack(push, 1)
struct alignas(32) Order {
    uint64_t order_id;
    uint64_t client_order_id;
    uint64_t timestamp_ns;
    uint64_t instrument_id;
    OrderSide side;
    OrderType type;
    OrderStatus status;
    double price;
    uint64_t quantity;
    uint64_t filled_quantity;
    uint64_t last_update_ns;
    uint32_t flags;
    
    [[nodiscard]] bool is_active() const noexcept {
        return status == OrderStatus::NEW || status == OrderStatus::PARTIAL;
    }
    
    [[nodiscard]] bool is_complete() const noexcept {
        return status == OrderStatus::FILLED || 
               status == OrderStatus::CANCELLED ||
               status == OrderStatus::REJECTED;
    }
    
    [[nodiscard]] uint64_t leaves_quantity() const noexcept {
        return quantity - filled_quantity;
    }
};
#pragma pack(pop)

class OrderBook {
public:
    using PriceLevel = std::map<double, std::vector<Order>, std::greater<double>>;
    
    OrderBook(uint64_t instrument_id) : instrument_id_(instrument_id) {}
    
    void add_order(const Order& order) {
        std::unique_lock lock(mutex_);
        
        if (order.side == OrderSide::BUY) {
            bids_[order.price].push_back(order);
        } else {
            asks_[order.price].push_back(order);
        }
        
        orders_by_id_[order.order_id] = order;
        update_statistics(order);
    }
    
    std::optional<Order> get_order(uint64_t order_id) const {
        std::shared_lock lock(mutex_);
        auto it = orders_by_id_.find(order_id);
        if (it != orders_by_id_.end()) {
            return it->second;
        }
        return std::nullopt;
    }
    
    bool cancel_order(uint64_t order_id) {
        std::unique_lock lock(mutex_);
        auto it = orders_by_id_.find(order_id);
        if (it == orders_by_id_.end()) {
            return false;
        }
        
        Order& order = it->second;
        order.status = OrderStatus::CANCELLED;
        order.last_update_ns = core::Timestamp::now_ns();
        
        // Remove from price level
        if (order.side == OrderSide::BUY) {
            remove_from_level(bids_, order.price, order_id);
        } else {
            remove_from_level(asks_, order.price, order_id);
        }
        
        return true;
    }
    
    void update_order(uint64_t order_id, uint64_t filled_qty) {
        std::unique_lock lock(mutex_);
        auto it = orders_by_id_.find(order_id);
        if (it == orders_by_id_.end()) {
            return;
        }
        
        Order& order = it->second;
        order.filled_quantity = filled_qty;
        order.last_update_ns = core::Timestamp::now_ns();
        
        if (filled_qty >= order.quantity) {
            order.status = OrderStatus::FILLED;
            
            // Remove from price level
            if (order.side == OrderSide::BUY) {
                remove_from_level(bids_, order.price, order_id);
            } else {
                remove_from_level(asks_, order.price, order_id);
            }
        } else {
            order.status = OrderStatus::PARTIAL;
        }
    }
    
    [[nodiscard]] std::pair<double, double> best_bid_ask() const {
        std::shared_lock lock(mutex_);
        double best_bid = bids_.empty() ? 0.0 : bids_.begin()->first;
        double best_ask = asks_.empty() ? 0.0 : asks_.begin()->first;
        return {best_bid, best_ask};
    }
    
    [[nodiscard]] double mid_price() const {
        auto [bid, ask] = best_bid_ask();
        if (bid > 0 && ask > 0) {
            return (bid + ask) * 0.5;
        }
        return 0.0;
    }
    
    [[nodiscard]] double spread() const {
        auto [bid, ask] = best_bid_ask();
        if (bid > 0 && ask > 0) {
            return ask - bid;
        }
        return 0.0;
    }
    
    [[nodiscard]] uint64_t total_bid_volume() const {
        std::shared_lock lock(mutex_);
        uint64_t total = 0;
        for (const auto& [price, orders] : bids_) {
            for (const auto& order : orders) {
                total += order.leaves_quantity();
            }
        }
        return total;
    }
    
    [[nodiscard]] uint64_t total_ask_volume() const {
        std::shared_lock lock(mutex_);
        uint64_t total = 0;
        for (const auto& [price, orders] : asks_) {
            for (const auto& order : orders) {
                total += order.leaves_quantity();
            }
        }
        return total;
    }
    
private:
    uint64_t instrument_id_;
    mutable std::shared_mutex mutex_;
    PriceLevel bids_;
    PriceLevel asks_;
    std::unordered_map<uint64_t, Order> orders_by_id_;
    std::atomic<uint64_t> total_volume_{0};
    std::atomic<uint64_t> total_trades_{0};
    
    void remove_from_level(PriceLevel& level, double price, uint64_t order_id) {
        auto price_it = level.find(price);
        if (price_it != level.end()) {
            auto& orders = price_it->second;
            orders.erase(
                std::remove_if(orders.begin(), orders.end(),
                    [order_id](const Order& o) { return o.order_id == order_id; }),
                orders.end());
            
            if (orders.empty()) {
                level.erase(price_it);
            }
        }
    }
    
    void update_statistics(const Order& order) {
        total_volume_.fetch_add(order.quantity, std::memory_order_relaxed);
    }
};

class OrderManager {
public:
    OrderManager() : order_id_generator_(123456789) {}
    
    uint64_t generate_order_id() noexcept {
        return order_id_generator_.next();
    }
    
    uint64_t create_order(const Order& order_template) {
        Order order = order_template;
        order.order_id = generate_order_id();
        order.timestamp_ns = core::Timestamp::now_ns();
        order.status = OrderStatus::NEW;
        order.filled_quantity = 0;
        order.last_update_ns = order.timestamp_ns;
        
        // Get or create order book for this instrument
        auto& book = get_order_book(order.instrument_id);
        book.add_order(order);
        
        // Store in master list
        std::unique_lock lock(orders_mutex_);
        all_orders_[order.order_id] = order;
        
        return order.order_id;
    }
    
    bool cancel_order(uint64_t order_id) {
        std::shared_lock lock(orders_mutex_);
        auto it = all_orders_.find(order_id);
        if (it == all_orders_.end()) {
            return false;
        }
        
        const Order& order = it->second;
        auto& book = get_order_book(order.instrument_id);
        return book.cancel_order(order_id);
    }
    
    void update_order_fill(uint64_t order_id, uint64_t filled_qty) {
        std::shared_lock lock(orders_mutex_);
        auto it = all_orders_.find(order_id);
        if (it == all_orders_.end()) {
            return;
        }
        
        const Order& order = it->second;
        auto& book = get_order_book(order.instrument_id);
        book.update_order(order_id, filled_qty);
        
        // Update master record
        if (filled_qty >= order.quantity) {
            std::unique_lock update_lock(orders_mutex_);
            it->second.status = OrderStatus::FILLED;
            it->second.filled_quantity = filled_qty;
        }
    }
    
    [[nodiscard]] std::optional<Order> get_order(uint64_t order_id) const {
        std::shared_lock lock(orders_mutex_);
        auto it = all_orders_.find(order_id);
        if (it != all_orders_.end()) {
            return it->second;
        }
        return std::nullopt;
    }
    
    [[nodiscard]] uint64_t get_open_interest(OrderSide side) const {
        std::shared_lock lock(orders_mutex_);
        uint64_t total = 0;
        for (const auto& [id, order] : all_orders_) {
            if (order.side == side && order.is_active()) {
                total += order.leaves_quantity();
            }
        }
        return total;
    }
    
    [[nodiscard]] double get_total_exposure() const {
        std::shared_lock lock(orders_mutex_);
        double exposure = 0.0;
        for (const auto& [id, order] : all_orders_) {
            if (order.is_active()) {
                exposure += order.price * order.leaves_quantity();
            }
        }
        return exposure;
    }
    
private:
    mutable std::shared_mutex orders_mutex_;
    std::unordered_map<uint64_t, Order> all_orders_;
    mutable std::shared_mutex books_mutex_;
    std::unordered_map<uint64_t, std::unique_ptr<OrderBook>> order_books_;
    core::XorShift128 order_id_generator_;
    
    OrderBook& get_order_book(uint64_t instrument_id) {
        std::unique_lock lock(books_mutex_);
        auto it = order_books_.find(instrument_id);
        if (it == order_books_.end()) {
            auto book = std::make_unique<OrderBook>(instrument_id);
            it = order_books_.emplace(instrument_id, std::move(book)).first;
        }
        return *it->second;
    }
};

} // namespace hft::order