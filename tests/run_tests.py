#!/usr/bin/env python3
"""run_tests.py - test runner for the mini-NPU.

1. builds a list of jobs (directed edge cases + random ones)
2. writes them to jobs.bin
3. runs the Verilator simulation (host harness + RISC-V firmware + tile)
4. checks every result against a NumPy golden model
5. prints a per-job report with status, latency and tile utilization

Usage:
    python3 tests/run_tests.py                  # default regression
    python3 tests/run_tests.py --random 50 --seed 7
    python3 tests/run_tests.py --trace          # also dump build/wave.vcd (needs make TRACE=1)
    python3 tests/run_tests.py --spike          # also check every job on Spike (RISC-V software)
"""
import argparse
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
SIM = BUILD / "obj_dir" / "Vsoc_top"
FIRMWARE = BUILD / "firmware.bin"

TILE_SRAM_WORDS = 1024
STATUS_OK, STATUS_TOO_BIG, STATUS_DIMS = 0, 1, 2
STATUS_NAME = {0: "OK", 1: "ERR_TOO_BIG", 2: "ERR_DIMS", 0xFFFFFFFF: "NO_COMPLETION"}


def make_jobs(num_random, seed):
    rng = np.random.default_rng(seed)
    jobs = []

    def add(m, n, k, lo=-128, hi=127, name=""):
        a = rng.integers(lo, hi + 1, size=(m, k), dtype=np.int64)
        b = rng.integers(lo, hi + 1, size=(k, n), dtype=np.int64)
        jobs.append({"id": len(jobs), "m": m, "n": n, "k": k, "a": a, "b": b, "name": name})

    # directed edge cases
    add(1, 1, 1, name="1x1x1")
    add(2, 3, 4, name="non-square")
    add(1, 32, 1, name="outer product row")
    add(16, 16, 16, name="16x16x16")
    add(18, 18, 18, name="largest cube that fits")
    add(8, 8, 48, name="long K")
    add(4, 4, 4, lo=-(2**31), hi=2**31 - 1, name="int32 wrap-around")
    add(20, 20, 20, name="too big for tile SRAM")
    add(0, 4, 4, name="zero dimension")
    # random jobs
    for _ in range(num_random):
        m, n, k = (int(x) for x in rng.integers(1, 13, size=3))
        add(m, n, k, name="random")
    return jobs


def expected_status(job):
    m, n, k = job["m"], job["n"], job["k"]
    if m == 0 or n == 0 or k == 0:
        return STATUS_DIMS
    if m * k + k * n + m * n > TILE_SRAM_WORDS:
        return STATUS_TOO_BIG
    return STATUS_OK


def golden(job):
    """int32 wrap-around matrix multiply, returned as uint32."""
    c = (job["a"] @ job["b"]) & 0xFFFFFFFF
    return c.astype(np.uint32)


def write_jobs(path, jobs):
    with open(path, "wb") as f:
        f.write(struct.pack("<II", 0x4A55504E, len(jobs)))
        for j in jobs:
            f.write(struct.pack("<IIII", j["id"], j["m"], j["n"], j["k"]))
            f.write((j["a"] & 0xFFFFFFFF).astype("<u4").tobytes())
            f.write((j["b"] & 0xFFFFFFFF).astype("<u4").tobytes())


def read_results(path):
    results = {}
    with open(path, "rb") as f:
        magic, count = struct.unpack("<II", f.read(8))
        assert magic == 0x5250504E, "bad results file"
        for _ in range(count):
            jid, done, status, fw_cyc, tile_cyc = struct.unpack("<IIIII", f.read(20))
            sub, comp = struct.unpack("<QQ", f.read(16))
            m, n = struct.unpack("<II", f.read(8))
            c = np.frombuffer(f.read(4 * m * n), dtype="<u4").reshape(m, n) if m * n else None
            results[jid] = dict(done=done, status=status, fw_cycles=fw_cyc,
                                tile_cycles=tile_cyc, latency=comp - sub, c=c)
    return results


# ---------------- Spike reference (RISC-V software on the official ISA simulator) ----------
SPIKE = shutil.which("spike") or "/opt/riscv/bin/spike"
REF_SRCS = ["sw/ref/start.S", "sw/ref/htif.c", "sw/ref/matmul_ref.c"]
RV_FLAGS = ["--target=riscv32-unknown-elf", "-march=rv32im_zicsr", "-mabi=ilp32", "-mno-relax",
            "-O2", "-ffreestanding", "-nostdlib", "-fno-builtin", "-fuse-ld=lld",
            "-Wl,--no-relax", "-T", "sw/ref/link_spike.ld"]


def fnv1a(words):
    h = 2166136261
    for w in words:
        h = ((h ^ int(w)) * 16777619) & 0xFFFFFFFF
    return h


def write_ref_data(path, jobs):
    """C file with the jobs that are valid for the tile, used by sw/ref/matmul_ref.c."""
    ok = [j for j in jobs if expected_status(j) == STATUS_OK]
    out = ["#include <stdint.h>",
           "typedef struct { uint32_t id, m, n, k; const int32_t *a, *b; } ref_job_t;"]
    for j in ok:
        for name in ("a", "b"):
            vals = ", ".join(f"0x{int(v) & 0xFFFFFFFF:08x}u" for v in j[name].ravel())
            out.append(f"static const uint32_t {name}{j['id']}[] = {{{vals}}};")
    out.append(f"const uint32_t NUM_JOBS = {len(ok)};")
    out.append("const ref_job_t JOBS[] = {")
    out += [f"  {{{j['id']}, {j['m']}, {j['n']}, {j['k']}, "
            f"(const int32_t *)a{j['id']}, (const int32_t *)b{j['id']}}}," for j in ok]
    out.append("};")
    path.write_text("\n".join(out) + "\n")


def run_spike_reference(jobs):
    """Build and run sw/ref on Spike. Returns {job_id: (checksum, instret)} or None."""
    if not Path(SPIKE).exists():
        print("Spike not found: install it (scripts/setup_ubuntu.sh) or drop --spike")
        return None
    data = BUILD / "jobs_data.c"
    elf = BUILD / "matmul_ref.elf"
    write_ref_data(data, jobs)
    cc = subprocess.run(["clang", *RV_FLAGS, "-Isw/ref", *REF_SRCS, str(data), "-o", str(elf)],
                        cwd=ROOT, capture_output=True, text=True)
    if cc.returncode != 0:
        sys.exit("Spike reference build failed:\n" + cc.stderr)
    r = subprocess.run([SPIKE, "--isa=rv32im_zicsr_zicntr", "-m0x80000000:0x100000", str(elf)],
                       capture_output=True, text=True, timeout=300)
    (BUILD / "spike.log").write_text(r.stdout + r.stderr)
    out = {}
    for m in re.finditer(r"job (\d+) checksum 0x([0-9a-f]+) instret (\d+)", r.stdout):
        out[int(m[1])] = (int(m[2], 16), int(m[3]))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--random", type=int, default=20, help="number of random jobs")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--submit-interval", type=int, default=200, help="cycles between submissions")
    ap.add_argument("--trace", action="store_true", help="dump build/wave.vcd")
    ap.add_argument("--spike", action="store_true", help="also check every job on Spike")
    args = ap.parse_args()

    if not SIM.exists() or not FIRMWARE.exists():
        sys.exit("simulator or firmware missing: run `make` first")

    jobs = make_jobs(args.random, args.seed)
    jobs_file, results_file = BUILD / "jobs.bin", BUILD / "results.bin"
    write_jobs(jobs_file, jobs)

    cmd = [str(SIM), "--firmware", str(FIRMWARE), "--jobs", str(jobs_file),
           "--results", str(results_file), "--submit-interval", str(args.submit_interval)]
    if args.trace:
        cmd += ["--trace", str(BUILD / "wave.vcd")]
    print("$", " ".join(cmd))
    proc = subprocess.run(cmd, capture_output=True, text=True)
    log = BUILD / "sim.log"
    log.write_text(proc.stdout + proc.stderr)
    print(f"simulator exit code {proc.returncode}, log: {log.relative_to(ROOT)}")
    if proc.returncode != 0:
        print(proc.stdout[-2000:], proc.stderr[-2000:])

    results = read_results(results_file)
    spike = run_spike_reference(jobs) if args.spike else None

    print(f"\n{'id':>3} {'name':<24} {'MxNxK':<10} {'status':<14} {'data':<5} "
          f"{'fw_cyc':>8} {'tile_cyc':>8} {'tile%':>6} {'latency':>8}"
          + (f" {'spike':<5} {'spk_instr':>9}" if spike is not None else "") + "  result")
    failures = 0
    for j in jobs:
        r = results[j["id"]]
        exp = expected_status(j)
        ok = bool(r["done"]) and r["status"] == exp
        data = "-"
        spk = "-"
        spk_instr = ""
        if ok and exp == STATUS_OK:
            match = np.array_equal(r["c"], golden(j))
            data = "ok" if match else "BAD"
            ok = ok and match
            if spike is not None:
                got = spike.get(j["id"])
                if got is None:
                    spk, ok = "MISS", False
                else:
                    same = got[0] == fnv1a(golden(j).ravel()) == fnv1a(r["c"].ravel())
                    spk, spk_instr = ("ok" if same else "BAD"), str(got[1])
                    ok = ok and same
        util = 100.0 * r["tile_cycles"] / r["fw_cycles"] if r["fw_cycles"] else 0.0
        failures += 0 if ok else 1
        dims = f"{j['m']}x{j['n']}x{j['k']}"
        print(f"{j['id']:>3} {j['name']:<24} {dims:<10} {STATUS_NAME.get(r['status'], r['status']):<14} "
              f"{data:<5} {r['fw_cycles']:>8} {r['tile_cycles']:>8} {util:>5.1f}% {r['latency']:>8}"
              + (f" {spk:<5} {spk_instr:>9}" if spike is not None else "") + "  "
              f"{'PASS' if ok else 'FAIL (expected ' + STATUS_NAME[exp] + ')'}")

    ok_jobs = [results[j["id"]] for j in jobs if expected_status(j) == STATUS_OK]
    tile = sum(r["tile_cycles"] for r in ok_jobs)
    total = sum(r["fw_cycles"] for r in ok_jobs)
    print(f"\nTile busy {tile} of {total} firmware cycles ({100.0 * tile / max(total, 1):.1f}%): "
          "the rest is the scheduler copying data. See docs/EXERCISES.md (DMA).")
    print(f"{len(jobs) - failures}/{len(jobs)} jobs passed")
    if failures or proc.returncode != 0:
        print("REGRESSION FAILED")
        sys.exit(1)
    print("REGRESSION PASSED")


if __name__ == "__main__":
    main()
