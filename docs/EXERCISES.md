# Practice exercises

Do them in order. Each one says what to build, a hint, and how to prove it works.
After every exercise, `make test` must still pass.

## 1. Read the waves (warm-up)

Build with `make clean && make TRACE=1`, run `python3 tests/run_tests.py --random 2 --trace`
and open `build/wave.vcd` in GTKWave.

- Find the cycle where the host bumps `SQ.tail` (RAM write at `0x8004`) and the first
  firmware read of it.
- Find `tile.busy` rising and falling for job 0. Count the cycles and compare with
  `tile_cycles` in the report.
- **Done when** you can explain the whole life of job 1 from the waveform alone.

## 2. Add an error case

Add status `JOB_STATUS_ERR_ADDR = 3`: the firmware rejects a job whose A, B or C buffer is
outside `DATA_BASE..DATA_END`.

- Hint: validate in `run_job()`; add the code in `npu_map.h`.
- Add a directed job in `run_tests.py` with a bad address (you will need a field to
  override the address in the host, for example via `flags`).
- **Done when** the new job reports `ERR_ADDR` and every other job still passes.

## 3. DMA engine (the big one)

Give the tile a DMA: registers for source address, destination offset and length, so it
copies main RAM to tile SRAM (and back) by itself.

- Hint: the tile needs a bus master port. The simplest option is a second port into the
  RAM array in `soc_top.sv`.
- The firmware programs DMA-in A, DMA-in B, compute, DMA-out C, and only waits.
- **Done when** "Tile busy" in the report goes from ~9% to above 50%.

## 4. Doorbell and interrupts instead of polling

PicoRV32 supports interrupts (`ENABLE_IRQ`). Add a doorbell register the host writes after
bumping the tail, and raise an IRQ when the tile finishes.

- Hint: see the PicoRV32 README, section "Custom Instructions for IRQ Handling".
- **Done when** the firmware sleeps (`waitirq`) while idle and the regression passes.

## 5. Two tiles

Instantiate a second `npu_tile` at another address and let the firmware keep both busy.

- Think about: which job goes where, and in which order completions are reported.
- **Done when** total cycles for the 60-job stress run drop clearly versus one tile.

## 6. Memory-latency experiment

Add a configurable number of wait cycles to RAM reads in `soc_top.sv` (a parameter or a
plusarg). Run the regression with 0, 2, 5 and 10 wait cycles.

- Plot firmware cycles per job versus latency.
- Question to answer: why does a core that can only have one memory request in flight
  suffer so much, and what would many outstanding requests change?
- **Done when** you have the plot and a one-paragraph answer.

## 7. Idle power state

After N idle polling loops with an empty queue, the firmware writes a `POWER_STATE`
register (new MMIO) to "low power"; it returns to "active" when work arrives.

- The host checks the register and counts the transitions.
- **Done when** a test with long gaps between submissions shows low-power entries and
  every job still completes.

## 8. Stronger checking

- Add a check that every completion arrives exactly once and in submission order.
- Add a random test where the host stalls and doesn't consume completions for a while (CQ
  full). Does the firmware wait correctly?
- **Done when** both checks run in the default regression.

## 9. ISA tests on the core

Compile some tests from `riscv-tests` (`rv32ui`) for this memory map and run them on the
SoC instead of the scheduler firmware, reporting pass/fail through `SIM_EXIT`.

- **Done when** at least the `add`, `lw`, `sw` and `beq` tests pass.

## 11. From an "emulation" failure to a directed test

This mirrors how verification and emulation teams work together: a long random run finds a
bug, and someone turns it into a small, repeatable test.

- Plant a subtle bug that only shows up in rare cases (for example, the tile gives a wrong
  result only when `K == 7`, or the firmware mishandles the queue wrapping past entry 15).
- Find it with a long random run (`--random 200`, different seeds).
- Reduce it: find the smallest job that fails, and add it as a named directed case in
  `make_jobs()` so it runs in every regression.
- **Done when** the directed test fails with the bug, passes without it, and you can
  explain in two sentences how you went from a random failure to the root cause.

## 10. Continuous integration

Add a GitHub Actions workflow that installs Verilator, clang and lld, runs `make test` on
every push, and uploads `build/sim.log` as an artifact.

- **Done when** the badge on your repo is green and a planted bug turns it red.
