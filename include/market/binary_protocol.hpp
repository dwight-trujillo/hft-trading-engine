#pragma once

#include <cstdint>
#include <cstring>
#include <arpa/inet.h>
#include "market/data_types.hpp"

namespace hft::market {

// Packed structures for wire‑format mapping
#pragma pack(push, 1)
struct BinaryHeader {
    uint16_t message_length;
    uint8_t  message_type;
    uint64_t timestamp_ns;
};

struct QuoteMessage {
    BinaryHeader header;
    uint64_t     instrument_id;
    uint64_t     bid_price;      // fixed‑point, e.g., 1e-8 scaling
    uint64_t     ask_price;
    uint32_t     bid_size;
    uint32_t     ask_size;
};

struct TradeMessage {
    BinaryHeader header;
    uint64_t     instrument_id;
    uint64_t     price;
    uint32_t     size;
    uint64_t     trade_id;
    uint8_t      side;            // 0=buy, 1=sell
};
#pragma pack(pop)

// Endian conversion helpers
inline void network_to_host(QuoteMessage& msg) {
    msg.header.message_length = ntohs(msg.header.message_length);
    msg.header.message_type   = msg.header.message_type;   // single byte
    msg.header.timestamp_ns   = be64toh(msg.header.timestamp_ns);
    msg.instrument_id         = be64toh(msg.instrument_id);
    msg.bid_price             = be64toh(msg.bid_price);
    msg.ask_price             = be64toh(msg.ask_price);
    msg.bid_size              = ntohl(msg.bid_size);
    msg.ask_size              = ntohl(msg.ask_size);
}

inline void network_to_host(TradeMessage& msg) {
    msg.header.message_length = ntohs(msg.header.message_length);
    msg.header.timestamp_ns   = be64toh(msg.header.timestamp_ns);
    msg.instrument_id         = be64toh(msg.instrument_id);
    msg.price                 = be64toh(msg.price);
    msg.size                  = ntohl(msg.size);
    msg.trade_id              = be64toh(msg.trade_id);
    msg.side                  = msg.side;
}

} // namespace hft::market