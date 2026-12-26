#!/bin/sh
# Installs Clang 23 on Ubuntu 24.04 from the package server of LLVM, for CI.
set -eu
key=/usr/share/keyrings/llvm.asc
curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | sudo tee "$key" > /dev/null
echo "8b2a587ffd672c4687e7581dad4b2f6c1bb2ad6b480cd9771ba2ff48e0b8c75d  $key" | sha256sum --check
echo "deb [signed-by=$key] https://apt.llvm.org/noble/ llvm-toolchain-noble-23 main" |
  sudo tee /etc/apt/sources.list.d/llvm.list > /dev/null
sudo apt-get update -qq
sudo apt-get install -qq --no-install-recommends \
  clang-23 clang-format-23 clang-tidy-23 libc++-23-dev libc++abi-23-dev libclang-rt-23-dev lld-23 > /dev/null
clang++-23 --version
