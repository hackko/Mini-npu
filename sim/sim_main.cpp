// sim_main.cpp - host harness for the mini-NPU (Verilator)
//
// Plays the role of the host CPU + driver in a real system:
//   1. preloads the firmware into RAM through the DPI backdoor  (like an emulator transactor)
//   2. releases reset so the RISC-V scheduler boots
//   3. submits jobs on the submission queue while the chip runs
//   4. consumes completions from the completion queue
//   5. dumps results so tests/run_tests.py can compare them against a golden model
//
// Usage:
//   Vsoc_top --firmware build/firmware.bin --jobs jobs.bin --results results.bin
//            [--submit-interval 200] [--max-cycles 20000000] [--trace wave.vcd]

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "Vsoc_top.h"
#include "Vsoc_top__Dpi.h"
#include "svdpi.h"
#include "verilated.h"
#if VM_TRACE
#include "verilated_vcd_c.h"
#endif

#include "npu_map.h"

// ---------------------------------------------------------------- job model
struct Job {
    uint32_t id, m, n, k;
    std::vector<uint32_t> a, b;
    uint32_t a_addr = 0, b_addr = 0, c_addr = 0;
    uint64_t submit_cycle = 0, complete_cycle = 0;
    uint32_t status = 0xFFFFFFFF, fw_cycles = 0, tile_cycles = 0;
    bool submitted = false, completed = false;
};

static uint32_t rd32(FILE *f) {
    uint32_t v;
    if (fread(&v, 4, 1, f) != 1) { fprintf(stderr, "[host] truncated jobs file\n"); exit(2); }
    return v;
}

static std::vector<Job> load_jobs(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    if (rd32(f) != 0x4A55504E) { fprintf(stderr, "[host] bad jobs file magic\n"); exit(2); }  // "NPUJ"
    uint32_t count = rd32(f);
    std::vector<Job> jobs(count);
    for (auto &j : jobs) {
        j.id = rd32(f); j.m = rd32(f); j.n = rd32(f); j.k = rd32(f);
        j.a.resize(size_t(j.m) * j.k);
        j.b.resize(size_t(j.k) * j.n);
        for (auto &v : j.a) v = rd32(f);
        for (auto &v : j.b) v = rd32(f);
    }
    fclose(f);
    return jobs;
}

// ---------------------------------------------------------------- RAM backdoor
// These call the DPI functions exported by soc_top.sv.
static void mem_wr(uint32_t addr, uint32_t data) { ram_write((int)addr, (int)data); }
static uint32_t mem_rd(uint32_t addr) { return (uint32_t)ram_read((int)addr); }

// ---------------------------------------------------------------- main
int main(int argc, char **argv) {
    Verilated::commandArgs(argc, argv);

    std::string fw_path, jobs_path, results_path, trace_path;
    uint64_t max_cycles = 20000000, submit_interval = 200;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&](void) -> std::string {
            if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", a.c_str()); exit(2); }
            return argv[++i];
        };
        if (a == "--firmware") fw_path = next();
        else if (a == "--jobs") jobs_path = next();
        else if (a == "--results") results_path = next();
        else if (a == "--trace") trace_path = next();
        else if (a == "--max-cycles") max_cycles = std::stoull(next());
        else if (a == "--submit-interval") submit_interval = std::stoull(next());
    }
    if (fw_path.empty() || jobs_path.empty() || results_path.empty()) {
        fprintf(stderr, "usage: %s --firmware F --jobs F --results F [--trace F]\n", argv[0]);
        return 2;
    }

    auto top = std::make_unique<Vsoc_top>();
    svSetScope(svGetScopeFromName("TOP.soc_top"));

#if VM_TRACE
    std::unique_ptr<VerilatedVcdC> tfp;
    if (!trace_path.empty()) {
        Verilated::traceEverOn(true);
        tfp = std::make_unique<VerilatedVcdC>();
        top->trace(tfp.get(), 99);
        tfp->open(trace_path.c_str());
    }
#else
    if (!trace_path.empty())
        fprintf(stderr, "[host] warning: built without tracing (make TRACE=1)\n");
#endif

    uint64_t cycle = 0;
    auto tick = [&]() {
        top->clk = 0; top->eval();
#if VM_TRACE
        if (tfp) tfp->dump(2 * cycle);
#endif
        top->clk = 1; top->eval();
#if VM_TRACE
        if (tfp) tfp->dump(2 * cycle + 1);
#endif
        cycle++;
    };

    // ---- 1. hold reset and preload RAM through the backdoor
    top->resetn = 0;
    tick();
    for (uint32_t addr = 0; addr < RAM_SIZE; addr += 4) mem_wr(addr, 0);

    FILE *fw = fopen(fw_path.c_str(), "rb");
    if (!fw) { perror(fw_path.c_str()); return 2; }
    uint32_t addr = 0, word;
    size_t got;
    while ((got = fread(&word, 1, 4, fw)) > 0) {
        if (got < 4) word &= (1u << (8 * got)) - 1;
        mem_wr(addr, word);
        addr += 4;
    }
    fclose(fw);
    printf("[host] firmware loaded: %u bytes\n", addr);

    std::vector<Job> jobs = load_jobs(jobs_path.c_str());
    uint32_t next_free = DATA_BASE;
    for (auto &j : jobs) {
        uint32_t need = 4 * (uint32_t)(j.a.size() + j.b.size() + size_t(j.m) * j.n);
        if (next_free + need > DATA_END) {
            fprintf(stderr, "[host] out of data memory at job %u\n", j.id);
            return 2;
        }
        j.a_addr = next_free; next_free += 4 * (uint32_t)j.a.size();
        j.b_addr = next_free; next_free += 4 * (uint32_t)j.b.size();
        j.c_addr = next_free; next_free += 4 * j.m * j.n;
    }
    printf("[host] %zu jobs, data buffers use %u bytes\n", jobs.size(), next_free - DATA_BASE);

    for (int i = 0; i < 5; i++) tick();
    top->resetn = 1;

    // ---- 2. run: submit jobs over time, consume completions
    size_t next_job = 0, completed = 0;
    uint32_t sq_tail = 0, cq_head = 0;
    bool stop_sent = false;
    int rc = 0;

    while (true) {
        tick();

        // submit one job every `submit_interval` cycles if the queue has room
        if (next_job < jobs.size() && cycle % submit_interval == 0) {
            uint32_t sq_head = mem_rd(SQ_BASE + SQ_HEAD_OFF);
            if (sq_tail - sq_head < QUEUE_DEPTH) {
                Job &j = jobs[next_job];
                for (size_t i = 0; i < j.a.size(); i++) mem_wr(j.a_addr + 4 * (uint32_t)i, j.a[i]);
                for (size_t i = 0; i < j.b.size(); i++) mem_wr(j.b_addr + 4 * (uint32_t)i, j.b[i]);
                uint32_t e = SQ_BASE + SQ_ENTRY_OFF + (sq_tail & (QUEUE_DEPTH - 1)) * sizeof(job_desc_t);
                const uint32_t desc[8] = {j.id, j.m, j.n, j.k, j.a_addr, j.b_addr, j.c_addr, 0};
                for (int w = 0; w < 8; w++) mem_wr(e + 4 * w, desc[w]);
                // descriptor first, tail last: the firmware must never see a half-written job
                mem_wr(SQ_BASE + SQ_TAIL_OFF, ++sq_tail);
                j.submitted = true;
                j.submit_cycle = cycle;
                next_job++;
            }
        }

        // consume completions
        uint32_t cq_tail = mem_rd(CQ_BASE + CQ_TAIL_OFF);
        while (cq_head != cq_tail) {
            uint32_t e = CQ_BASE + CQ_ENTRY_OFF + (cq_head & (QUEUE_DEPTH - 1)) * sizeof(cpl_t);
            uint32_t id = mem_rd(e);
            for (auto &j : jobs) {
                if (j.id == id && j.submitted && !j.completed) {
                    j.status = mem_rd(e + 4);
                    j.fw_cycles = mem_rd(e + 8);
                    j.tile_cycles = mem_rd(e + 12);
                    j.complete_cycle = cycle;
                    j.completed = true;
                    completed++;
                    break;
                }
            }
            mem_wr(CQ_BASE + CQ_HEAD_OFF, ++cq_head);
        }

        if (completed == jobs.size() && !stop_sent) {
            mem_wr(SQ_BASE + SQ_STOP_OFF, 1);
            stop_sent = true;
        }
        if (top->exit_valid) {
            printf("[host] firmware exited with code %u at cycle %llu\n",
                   top->exit_code, (unsigned long long)cycle);
            rc = top->exit_code ? 1 : 0;
            break;
        }
        if (top->trap) {
            fprintf(stderr, "[host] ERROR: CPU trap at cycle %llu\n", (unsigned long long)cycle);
            rc = 3; break;
        }
        if (top->bus_error) {
            fprintf(stderr, "[host] ERROR: bus error at cycle %llu\n", (unsigned long long)cycle);
            rc = 4; break;
        }
        if (cycle >= max_cycles) {
            fprintf(stderr, "[host] ERROR: timeout after %llu cycles (%zu/%zu jobs done)\n",
                    (unsigned long long)cycle, completed, jobs.size());
            rc = 5; break;
        }
    }

    // ---- 3. dump results for the Python checker
    FILE *rf = fopen(results_path.c_str(), "wb");
    if (!rf) { perror(results_path.c_str()); return 2; }
    auto w32 = [&](uint32_t v) { fwrite(&v, 4, 1, rf); };
    auto w64 = [&](uint64_t v) { fwrite(&v, 8, 1, rf); };
    w32(0x5250504E);  // "NPPR"
    w32((uint32_t)jobs.size());
    for (auto &j : jobs) {
        w32(j.id); w32(j.completed ? 1 : 0); w32(j.status);
        w32(j.fw_cycles); w32(j.tile_cycles);
        w64(j.submit_cycle); w64(j.complete_cycle);
        w32(j.m); w32(j.n);
        for (uint32_t i = 0; i < j.m * j.n; i++) w32(mem_rd(j.c_addr + 4 * i));
    }
    fclose(rf);

#if VM_TRACE
    if (tfp) tfp->close();
#endif
    top->final();
    return rc;
}
