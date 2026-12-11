#!/usr/bin/env bash
# Installs every tool these RISC-V projects use, on Ubuntu 24.04 (native or WSL2).
# Ubuntu 22.04 also works, but its Verilator (4.038) is old: prefer 24.04.
#
#   bash scripts/setup_ubuntu.sh            # apt packages + Spike
#   SKIP_SPIKE=1 bash scripts/setup_ubuntu.sh
#
# Versions this was tested with:
#   Verilator 5.020, riscv64-unknown-elf-gcc 13.2, clang/lld 18,
#   Spike 1.1.1-dev (riscv-isa-sim commit 6e069e9)
set -euo pipefail

SPIKE_COMMIT=${SPIKE_COMMIT:-6e069e9}
PREFIX=${PREFIX:-/opt/riscv}
SRC=${SRC:-$HOME/src}

echo "== 1/3 apt packages"
sudo apt-get update
sudo apt-get install -y \
    build-essential git make python3 python3-numpy \
    verilator gtkwave \
    gcc-riscv64-unknown-elf binutils-riscv64-unknown-elf \
    clang lld llvm \
    device-tree-compiler

if [[ "${SKIP_SPIKE:-0}" == "1" ]]; then
    echo "SKIP_SPIKE=1: not building Spike"
else
    echo "== 2/3 Spike (RISC-V ISA reference simulator), built from source"
    mkdir -p "$SRC"
    if [[ ! -d "$SRC/riscv-isa-sim" ]]; then
        git clone https://github.com/riscv-software-src/riscv-isa-sim.git "$SRC/riscv-isa-sim"
    fi
    cd "$SRC/riscv-isa-sim"
    git fetch --quiet origin
    git checkout --quiet "$SPIKE_COMMIT"
    git submodule update --init          # berkeley-softfloat-3 (build fails without it)
    mkdir -p build && cd build
    ../configure --prefix="$PREFIX" --without-boost --without-boost-asio --without-boost-regex
    make -j"$(nproc)"
    sudo make install
    sudo ln -sf "$PREFIX/bin/spike" /usr/local/bin/spike
fi

echo "== 3/3 versions"
verilator --version
riscv64-unknown-elf-gcc --version | head -1
clang --version | head -1
command -v spike >/dev/null && spike --help 2>&1 | head -1 || echo "spike: not installed"
echo "done"
