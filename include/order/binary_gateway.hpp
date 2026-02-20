#pragma once

#include "order/order_gateway.hpp"
#include <cstdint>
#include <sys/socket.h>

namespace hft::order {

#pragma pack(push, 1)
struct NewOrderMessage {
    uint8_t  msg_type = 0x10;  // new order
    uint32_t order_id;
    uint64_t instrument_id;
    uint8_t  side;              // 0=buy,1=sell
    uint8_t  type;              // 0=market,1=limit
    uint64_t price;             // fixed‑point, e.g., 1e-8 scaling
    uint32_t quantity;
    uint64_t timestamp_ns;
};
#pragma pack(pop)

class BinaryOrderGateway : public OrderGateway {
public:
    BinaryOrderGateway(int fd) : fd_(fd) {}

    bool send_order(const Order& order) override {
        NewOrderMessage msg;
        msg.order_id        = htobe32(order.order_id);
        msg.instrument_id   = htobe64(order.instrument_id);
        msg.side            = static_cast<uint8_t>(order.side);
        msg.type            = static_cast<uint8_t>(order.type);
        msg.price           = htobe64(static_cast<uint64_t>(order.price * 1e8));
        msg.quantity        = htobe32(order.quantity);
        msg.timestamp_ns    = htobe64(order.timestamp_ns);

        ssize_t sent = send(fd_, &msg, sizeof(msg), MSG_NOSIGNAL);
        return sent == sizeof(msg);
    }

    bool cancel_order(uint64_t order_id) override {
        // Send cancel message (similar binary struct)
        return false;
    }

    bool supports_instrument(uint64_t instrument_id) const override {
        // Could check against a list
        return true;
    }

    void disconnect() override {
        close(fd_);
    }

private:
    int fd_;
};

} // namespace hft::order