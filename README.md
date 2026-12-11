# mini-NPU

A tiny neural-processing-unit SoC you can read in an afternoon and run in a second.
It follows the same pattern as real AI accelerators: a **RISC-V control core** that
schedules work, a **compute tile** that does the math, and **submission/completion
queues** shared with a **host**. Everything runs in Verilator on a laptop.

```
 host harness (C++)          SoC (Verilog, simulated by Verilator)
 + Python test runner   ┌──────────────────────────────────────────────────┐
                        │  PicoRV32 RISC-V core  ── runs scheduler firmware │
  jobs.bin ──►  DPI-C   │        │ bus                                      │
  results.bin ◄ backdoor│        ├── RAM 256 KiB: firmware, SQ, CQ, buffers │
  (the "transactor")    │        ├── UART_TX / SIM_EXIT                     │
                        │        └── NPU tile: registers + 4 KiB SRAM + MAC │
                        └──────────────────────────────────────────────────┘
```

## What happens in one job

1. The host writes matrices A and B into RAM, then a 32-byte job descriptor into the
   **submission queue (SQ)**, then bumps `SQ.tail` (descriptor first, tail last).
2. The RISC-V firmware sees `head != tail`, validates the descriptor, copies A and B
   into the tile's local SRAM, programs M/N/K and offsets, and writes `CTRL=1`.
3. The tile computes `C = A x B` with one multiply-accumulate per cycle.
4. The firmware copies C back to RAM, writes a completion (status + cycle counts) to the
   **completion queue (CQ)** and bumps `CQ.tail`.
5. The host consumes completions; at the end it sets `SQ.stop`, the firmware exits.
6. `tests/run_tests.py` compares every C against a NumPy golden model.
7. With `--spike`, the same jobs are also computed **in software** by a plain C matmul
   running on [Spike](https://github.com/riscv-software-src/riscv-isa-sim), the official
   RISC-V ISA simulator. Three independent answers must agree: NumPy, RTL tile, Spike.

## Quick start (Linux or WSL2 Ubuntu)

```bash
bash scripts/setup_ubuntu.sh   # apt packages + builds Spike into /opt/riscv (~10 min, once)
make            # builds firmware (clang -> rv32im) and the simulator
make test       # 29 jobs: directed edge cases + random, checked against NumPy
make spike      # same, plus every job recomputed in software on Spike
```

Only need the RTL part? `SKIP_SPIKE=1 bash scripts/setup_ubuntu.sh` (or just
`sudo apt install verilator clang lld llvm python3-numpy`).

Expected end of output:

```
Tile busy 16847 of 188664 firmware cycles (8.9%): the rest is the scheduler copying data.
29/29 jobs passed
REGRESSION PASSED
```

With `make spike` the table gets two more columns (`spike` = checksum of C on Spike matches,
`spk_instr` = instructions Spike needed to do the matmul in software):

```
 id name                     MxNxK      status   data  fw_cyc tile_cyc ... spike spk_instr  result
  3 16x16x16                 16x16x16   OK       ok     29788     4096 ... ok        36779  PASS
```

16x16x16 costs the tile 4096 MAC cycles; the same matmul in software is ~37k instructions,
which on PicoRV32 (CPI ~4-6) would be ~150k-220k cycles. That gap is why NPUs exist.

More options:

```bash
python3 tests/run_tests.py --random 60 --seed 42 --submit-interval 1   # stress the queues
make clean && make TRACE=1 && python3 tests/run_tests.py --random 2 --trace
gtkwave build/wave.vcd                                                  # look at the waves
```

The firmware log (`[fw] job 3 status=0 cycles=29788 tile_cycles=4096`) is in `build/sim.log`.

## Files

| File | Role | Real-world equivalent |
| --- | --- | --- |
| `sw/include/npu_map.h` | Memory map, registers, queue layout, status codes | Shared firmware/driver ABI header |
| `rtl/soc_top.sv` | CPU + RAM + MMIO + tile, bus decode, DPI backdoor | SoC top level |
| `rtl/npu_tile.sv` | Local SRAM + MAC engine + control registers | Compute tile / DPU |
| `third_party/picorv32/` | RISC-V core (ISC license, YosysHQ) | Control processor |
| `sw/fw/` | Boot code, linker script, scheduler loop | NPU firmware |
| `sim/sim_main.cpp` | Loads firmware, submits jobs, reads completions | Host driver + emulation transactor |
| `tests/run_tests.py` | Job generator, golden model, report | Test framework / regression |
| `sw/ref/` | Software matmul + HTIF console for Spike | ISA reference model run |
| `scripts/setup_ubuntu.sh` | Installs Verilator, toolchains, builds Spike | Lab setup |

## Things to notice

- **Data movement dominates.** The tile is busy less than 10% of the time; the RISC-V
  core spends the rest copying data. That is the "memory wall" in miniature, and why
  real accelerators have DMA engines and memory-centric designs. Exercise 3 fixes it.
- **Ordering matters.** The host writes the descriptor before the tail and the firmware
  writes the completion before its tail. Swap them and you get rare, nasty bugs.
- **The checker is real.** Planting a bug in the MAC (dropping the last product) makes the
  regression fail 12 of 14 jobs.

## Practice

Start with [docs/COMO_FUNCIONA.md](docs/COMO_FUNCIONA.md) (step-by-step guide in Spanish, including how Spike is used), then [docs/EXERCISES.md](docs/EXERCISES.md): eleven exercises, from reading waveforms to
adding a DMA engine, interrupts, a second tile, memory-latency experiments, turning a random failure into a directed test, and CI.

## Related projects

- [riscv-basic-soc](https://github.com/hackko/riscv-basic-soc): the smallest RISC-V SoC (core + RAM + UART) and the same program on Verilator and Spike.
- [riscv-verilator-tests](https://github.com/hackko/riscv-verilator-tests): the official riscv-tests on PicoRV32, instruction-by-instruction comparison against Spike, and experiments.

## License

Project code: MIT. PicoRV32: ISC (see `third_party/picorv32/LICENSE`).
