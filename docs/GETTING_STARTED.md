# Getting Started Guide

## Installation

### Prerequisites
- Linux (Ubuntu 20.04+ recommended)
- GCC 10+ or Clang 12+
- CMake 3.20+

### Step 1: Install Dependencies
```bash
# Ubuntu/Debian
sudo apt-get update
sudo apt-get install -y \
    build-essential \
    cmake \
    git \
    libyaml-cpp-dev \
    libssl-dev

# RHEL/CentOS
sudo yum install -y \
    gcc-c++ \
    cmake3 \
    git \
    yaml-cpp-devel \
    openssl-devel

# For binary exchanges, use the binary feed type in configuration.