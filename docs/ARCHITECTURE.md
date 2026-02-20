
#### **`docs/ARCHITECTURE.md`**
```markdown
# Architecture Overview

## System Architecture

The HFT Trading Engine follows a modular, event-driven architecture optimized for low latency.

### Core Components

1. **Market Data Handler**
   - Real-time market data ingestion
   - Multiple exchange protocols (WebSocket, FIX, REST)
   - Zero-copy parsing

2. **Order Manager**
   - Order lifecycle management
   - Order book maintenance
   - Execution tracking

3. **Risk Manager**
   - Pre-trade risk checks
   - Position limits
   - Exposure monitoring

4. **Strategy Engine**
   - Plugin-based strategy framework
   - Signal generation
   - Order submission

### Data Flow

Binary Protocol Integration
For the lowest latency, binary protocols map directly to C‑style structs. The engine provides interfaces (MarketDataFeed, OrderGateway) that allow you to implement exchange‑specific binary plugins. Example implementations for a hypothetical binary protocol demonstrate:

Packed structs with #pragma pack

Direct casting of socket buffers

Efficient endian conversion

Zero‑copy data flow into the lock‑free ring buffer