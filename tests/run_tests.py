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
"""
import argparse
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--random", type=int, default=20, help="number of random jobs")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--submit-interval", type=int, default=200, help="cycles between submissions")
    ap.add_argument("--trace", action="store_true", help="dump build/wave.vcd")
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

    print(f"\n{'id':>3} {'name':<24} {'MxNxK':<10} {'status':<14} {'data':<5} "
          f"{'fw_cyc':>8} {'tile_cyc':>8} {'tile%':>6} {'latency':>8}  result")
    failures = 0
    for j in jobs:
        r = results[j["id"]]
        exp = expected_status(j)
        ok = bool(r["done"]) and r["status"] == exp
        data = "-"
        if ok and exp == STATUS_OK:
            match = np.array_equal(r["c"], golden(j))
            data = "ok" if match else "BAD"
            ok = ok and match
        util = 100.0 * r["tile_cycles"] / r["fw_cycles"] if r["fw_cycles"] else 0.0
        failures += 0 if ok else 1
        dims = f"{j['m']}x{j['n']}x{j['k']}"
        print(f"{j['id']:>3} {j['name']:<24} {dims:<10} {STATUS_NAME.get(r['status'], r['status']):<14} "
              f"{data:<5} {r['fw_cycles']:>8} {r['tile_cycles']:>8} {util:>5.1f}% {r['latency']:>8}  "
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
