#pragma once

#include <atomic>
#include <cstddef>

namespace hft::core {

// Double-width atomic for versioned pointers (128-bit on x86_64)
template<typename T>
class VersionedPointer {
    struct alignas(16) DoubleWord {
        T* ptr;
        size_t version;
    };
    
    std::atomic<DoubleWord> data_;
    
public:
    VersionedPointer(T* ptr = nullptr) : data_{DoubleWord{ptr, 0}} {}
    
    T* load() const noexcept {
        return data_.load(std::memory_order_acquire).ptr;
    }
    
    std::pair<T*, size_t> load_with_version() const noexcept {
        DoubleWord dw = data_.load(std::memory_order_acquire);
        return {dw.ptr, dw.version};
    }
    
    bool compare_exchange(T*& expected_ptr, T* desired_ptr, 
                          size_t expected_version) noexcept {
        DoubleWord expected{expected_ptr, expected_version};
        DoubleWord desired{desired_ptr, expected_version + 1};
        return data_.compare_exchange_weak(
            expected, desired,
            std::memory_order_acq_rel,
            std::memory_order_acquire);
    }
};

// Fast pseudo-random number generator for order IDs
class XorShift128 {
    uint64_t s[2];
    
public:
    explicit XorShift128(uint64_t seed = 88172645463325252ULL) {
        s[0] = seed;
        s[1] = seed ^ 0x123456789ABCDEFULL;
    }
    
    uint64_t next() noexcept {
        uint64_t x = s[0];
        uint64_t y = s[1];
        s[0] = y;
        x ^= x << 23;
        s[1] = x ^ y ^ (x >> 17) ^ (y >> 26);
        return s[1] + y;
    }
};

} // namespace hft::core