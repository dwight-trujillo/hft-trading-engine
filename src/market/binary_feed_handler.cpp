#include "market/binary_protocol.hpp"
#include "core/ring_buffer.hpp"
#include "core/timestamp.hpp"
#include <sys/socket.h>
#include <unistd.h>
#include <cstring>

namespace hft::market {

class BinaryFeed : public MarketDataFeed {
public:
    BinaryFeed(int fd, size_t buffer_size = 65536)
        : fd_(fd), buffer_size_(buffer_size) {
        buffer_ = static_cast<uint8_t*>(aligned_alloc(64, buffer_size_));
        rx_ring_ = std::make_unique<core::LockFreeRingBuffer<MarketData, 65536>>();
    }

    ~BinaryFeed() {
        free(buffer_);
        close(fd_);
    }

    bool connect() override {
        // Already connected via fd (or implement connection logic)
        return fd_ >= 0;
    }

    void disconnect() override {
        close(fd_);
        fd_ = -1;
    }

    bool subscribe(std::string_view symbol) override {
        // For binary protocols, subscription might be handled out‑of‑band
        return true;
    }

    bool has_next() const override {
        return !rx_ring_->empty();
    }

    MarketData next() override {
        MarketData data;
        rx_ring_->try_pop(data);
        return data;
    }

    uint64_t latency_ns() const override {
        // Could compute average from stats
        return 0;
    }

    uint64_t messages_per_second() const override {
        // Return recent rate
        return msg_rate_.load(std::memory_order_relaxed);
    }

    // Main receive loop (runs on a dedicated thread)
    void receive_loop() {
        ssize_t bytes;
        while ((bytes = recv(fd_, buffer_ + offset_, buffer_size_ - offset_, 0)) > 0) {
            offset_ += bytes;
            process_buffer();
        }
    }

private:
    void process_buffer() {
        uint8_t* ptr = buffer_;
        while (offset_ >= sizeof(BinaryHeader)) {
            BinaryHeader* hdr = reinterpret_cast<BinaryHeader*>(ptr);
            uint16_t msg_len = ntohs(hdr->message_length);
            if (offset_ < msg_len) break; // incomplete message

            MarketData md;
            md.timestamp_ns = core::Timestamp::now_ns(); // arrival time
            md.exchange = Exchange::CUSTOM;
            md.msg_type = (hdr->message_type == 0x01) ? MessageType::QUOTE : MessageType::TRADE;

            if (hdr->message_type == 0x01) { // Quote
                QuoteMessage* quote = reinterpret_cast<QuoteMessage*>(ptr);
                network_to_host(*quote);
                md.instrument_id = quote->instrument_id;
                md.data.quote.bid_price = static_cast<double>(quote->bid_price) / 1e8;
                md.data.quote.ask_price = static_cast<double>(quote->ask_price) / 1e8;
                md.data.quote.bid_size = quote->bid_size;
                md.data.quote.ask_size = quote->ask_size;
            } else if (hdr->message_type == 0x02) { // Trade
                TradeMessage* trade = reinterpret_cast<TradeMessage*>(ptr);
                network_to_host(*trade);
                md.instrument_id = trade->instrument_id;
                md.data.trade.price = static_cast<double>(trade->price) / 1e8;
                md.data.trade.size = trade->size;
                md.data.trade.trade_id = trade->trade_id;
                md.data.trade.aggressive_side = (trade->side == 0);
            }

            // Push to lock‑free ring buffer (spin if full)
            while (!rx_ring_->try_push(std::move(md))) {
                _mm_pause();
            }
            msg_rate_.fetch_add(1, std::memory_order_relaxed);

            ptr += msg_len;
            offset_ -= msg_len;
        }

        // Move incomplete message to start of buffer
        if (offset_ > 0 && ptr != buffer_) {
            memmove(buffer_, ptr, offset_);
        }
    }

    int fd_;
    uint8_t* buffer_;
    size_t buffer_size_;
    size_t offset_ = 0;
    std::unique_ptr<core::LockFreeRingBuffer<MarketData, 65536>> rx_ring_;
    std::atomic<uint64_t> msg_rate_{0};
};

} // namespace hft::market