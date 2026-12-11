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

## Quick start (Linux or WSL2 Ubuntu)

```bash
sudo apt install verilator clang lld llvm python3-numpy
make            # builds firmware (clang -> rv32im) and the simulator
make test       # 29 jobs: directed edge cases + random, checked against NumPy
```

Expected end of output:

```
Tile busy 16847 of 188664 firmware cycles (8.9%): the rest is the scheduler copying data.
29/29 jobs passed
REGRESSION PASSED
```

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

## Things to notice

- **Data movement dominates.** The tile is busy less than 10% of the time; the RISC-V
  core spends the rest copying data. That is the "memory wall" in miniature, and why
  real accelerators have DMA engines and memory-centric designs. Exercise 3 fixes it.
- **Ordering matters.** The host writes the descriptor before the tail and the firmware
  writes the completion before its tail. Swap them and you get rare, nasty bugs.
- **The checker is real.** Planting a bug in the MAC (dropping the last product) makes the
  regression fail 12 of 14 jobs.

## Practice

Start with [docs/COMO_FUNCIONA.md](docs/COMO_FUNCIONA.md) (step-by-step guide in Spanish), then [docs/EXERCISES.md](docs/EXERCISES.md): eleven exercises, from reading waveforms to
adding a DMA engine, interrupts, a second tile, memory-latency experiments, turning a random failure into a directed test, and CI.

## License

Project code: MIT. PicoRV32: ISC (see `third_party/picorv32/LICENSE`).
