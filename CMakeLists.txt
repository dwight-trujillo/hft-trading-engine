# ... (existing)

# Market data library
add_library(hft_market STATIC
    src/market/feed_handler.cpp
    src/market/parser.cpp
    src/market/websocket_client.cpp
    src/market/binary_feed_handler.cpp   # new
)

# Order management library
add_library(hft_order STATIC
    src/order/order_manager.cpp
    src/order/order_gateway.cpp
    src/order/fix_gateway.cpp
    src/order/binary_gateway.cpp         # new
)