// include/core/ring_buffer.hpp
#pragma once

#include <atomic>
#include <array>
#include <cstddef>
#include <type_traits>

namespace hft {

template<typename T, size_t Capacity>
class alignas(64) LockFreeRingBuffer {
    static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0, 
                  "Capacity must be power of two");
    
    struct alignas(64) Slot {
        std::atomic<size_t> sequence{0};
        T data;
    };
    
    alignas(64) std::array<Slot, Capacity> buffer_;
    alignas(64) std::atomic<size_t> read_idx_{0};
    alignas(64) std::atomic<size_t> write_idx_{0};
    
public:
    bool try_push(T&& item) noexcept {
        const size_t pos = write_idx_.load(std::memory_order_relaxed);
        const size_t seq = buffer_[pos & (Capacity - 1)].sequence.load(std::memory_order_acquire);
        
        if (seq != pos) return false;
        
        if (!write_idx_.compare_exchange_weak(pos, pos + 1,
                                              std::memory_order_acq_rel,
                                              std::memory_order_relaxed)) {
            return false;
        }
        
        buffer_[pos & (Capacity - 1)].data = std::move(item);
        buffer_[pos & (Capacity - 1)].sequence.store(pos + 1,
                                                     std::memory_order_release);
        return true;
    }
    
    bool try_pop(T& item) noexcept {
        size_t pos = read_idx_.load(std::memory_order_relaxed);
        Slot& slot = buffer_[pos & (Capacity - 1)];
        const size_t seq = slot.sequence.load(std::memory_order_acquire);
        
        if (seq != pos + 1) return false;
        
        item = std::move(slot.data);
        slot.sequence.store(pos + Capacity, std::memory_order_release);
        read_idx_.store(pos + 1, std::memory_order_release);
        return true;
    }
    
    [[nodiscard]] size_t size() const noexcept {
        return write_idx_.load(std::memory_order_acquire) - 
               read_idx_.load(std::memory_order_acquire);
    }
    
    [[nodiscard]] bool empty() const noexcept {
        return size() == 0;
    }
};

} // namespace hft