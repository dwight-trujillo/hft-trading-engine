#pragma once

#include <memory>
#include <vector>
#include <stack>
#include <mutex>
#include <atomic>
#include <cstdlib>
#include <sys/mman.h>

namespace hft::core {

// Huge page allocator for reduced TLB misses
class HugePageAllocator {
public:
    static void* allocate(size_t size) {
        size = align_to_huge_page(size);
        void* ptr = mmap(nullptr, size,
                        PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB,
                        -1, 0);
        
        if (ptr == MAP_FAILED) {
            // Fall back to regular pages
            ptr = mmap(nullptr, size,
                      PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS,
                      -1, 0);
        }
        
        if (ptr == MAP_FAILED) {
            throw std::bad_alloc();
        }
        
        // Lock pages in memory to prevent swapping
        mlock(ptr, size);
        
        return ptr;
    }
    
    static void deallocate(void* ptr, size_t size) {
        size = align_to_huge_page(size);
        munlock(ptr, size);
        munmap(ptr, size);
    }
    
private:
    static size_t align_to_huge_page(size_t size) {
        constexpr size_t HUGE_PAGE_SIZE = 2 * 1024 * 1024; // 2MB
        return (size + HUGE_PAGE_SIZE - 1) & ~(HUGE_PAGE_SIZE - 1);
    }
};

// Thread-local memory pool
template<typename T, size_t ChunkSize = 1024>
class ThreadLocalPool {
    struct Chunk {
        std::array<T, ChunkSize> memory;
        std::bitset<ChunkSize> allocated;
        size_t free_count{ChunkSize};
        
        T* allocate() noexcept {
            for (size_t i = 0; i < ChunkSize; ++i) {
                if (!allocated.test(i)) {
                    allocated.set(i);
                    --free_count;
                    return &memory[i];
                }
            }
            return nullptr;
        }
        
        bool deallocate(T* ptr) noexcept {
            size_t index = ptr - &memory[0];
            if (index < ChunkSize) {
                allocated.reset(index);
                ++free_count;
                return true;
            }
            return false;
        }
        
        bool contains(T* ptr) const noexcept {
            return ptr >= &memory[0] && ptr < &memory[ChunkSize];
        }
    };
    
    std::vector<std::unique_ptr<Chunk>> chunks_;
    std::stack<T*> free_list_;
    
public:
    ThreadLocalPool(size_t preallocate_chunks = 4) {
        for (size_t i = 0; i < preallocate_chunks; ++i) {
            expand();
        }
    }
    
    T* allocate() noexcept {
        if (!free_list_.empty()) {
            T* ptr = free_list_.top();
            free_list_.pop();
            return ptr;
        }
        
        for (auto& chunk : chunks_) {
            if (chunk->free_count > 0) {
                return chunk->allocate();
            }
        }
        
        expand();
        return chunks_.back()->allocate();
    }
    
    void deallocate(T* ptr) noexcept {
        free_list_.push(ptr);
    }
    
    void cleanup() noexcept {
        for (auto& chunk : chunks_) {
            chunk->free_count = ChunkSize;
            chunk->allocated.reset();
        }
        while (!free_list_.empty()) {
            free_list_.pop();
        }
    }
    
private:
    void expand() {
        auto chunk = std::make_unique<Chunk>();
        chunks_.push_back(std::move(chunk));
    }
};

// Aligned allocator for SIMD types
template<typename T, size_t Alignment = 64>
class AlignedAllocator {
public:
    using value_type = T;
    
    T* allocate(size_t n) {
        if (n > std::numeric_limits<size_t>::max() / sizeof(T)) {
            throw std::bad_alloc();
        }
        
        void* ptr = aligned_alloc(Alignment, n * sizeof(T));
        if (!ptr) {
            throw std::bad_alloc();
        }
        
        return static_cast<T*>(ptr);
    }
    
    void deallocate(T* ptr, size_t) noexcept {
        free(ptr);
    }
    
    template<typename U>
    struct rebind {
        using other = AlignedAllocator<U, Alignment>;
    };
};

} // namespace hft::core