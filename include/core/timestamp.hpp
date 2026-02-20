#pragma once

#include <chrono>
#include <cstdint>
#include <x86intrin.h>

namespace hft::core {

class Timestamp {
public:
    static uint64_t now_ns() noexcept {
        return std::chrono::steady_clock::now()
            .time_since_epoch()
            .count();
    }
    
    static uint64_t rdtsc() noexcept {
        return __rdtsc();
    }
    
    // Convert TSC to nanoseconds using calibrated frequency
    static uint64_t tsc_to_ns(uint64_t tsc) noexcept {
        static double tsc_frequency = calibrate_tsc();
        return static_cast<uint64_t>(tsc / tsc_frequency);
    }
    
private:
    static double calibrate_tsc() noexcept {
        constexpr uint64_t CALIBRATION_MS = 100;
        auto start = std::chrono::steady_clock::now();
        uint64_t start_tsc = rdtsc();
        
        std::this_thread::sleep_for(std::chrono::milliseconds(CALIBRATION_MS));
        
        auto end = std::chrono::steady_clock::now();
        uint64_t end_tsc = rdtsc();
        
        auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            end - start).count();
        
        return static_cast<double>(end_tsc - start_tsc) / elapsed_ns;
    }
};

// RAII timer for latency measurement
class ScopedTimer {
    uint64_t& result_;
    uint64_t start_;
    
public:
    explicit ScopedTimer(uint64_t& result) : result_(result) {
        start_ = Timestamp::rdtsc();
    }
    
    ~ScopedTimer() {
        result_ = Timestamp::rdtsc() - start_;
    }
};

} // namespace hft::core