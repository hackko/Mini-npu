/*
 * main.c - mini-NPU scheduler firmware (runs on the PicoRV32 RISC-V core)
 *
 * Same job as the control processor in a real NPU:
 *   - wait for work from the host on the submission queue (SQ)
 *   - validate each job descriptor
 *   - move data into the compute tile's local SRAM
 *   - program the tile, start it, wait for it to finish
 *   - move results back to main memory
 *   - report status and timing on the completion queue (CQ)
 * The heavy math is done by the tile, not by this core.
 */
#include <stdint.h>
#include "npu_map.h"

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define barrier()   __asm__ volatile("" ::: "memory")

/* clang may emit calls to these for struct copies; provide them ourselves. */
void *memcpy(void *dst, const void *src, unsigned long n) {
    uint8_t *d = dst; const uint8_t *s = src;
    while (n--) *d++ = *s++;
    return dst;
}
void *memset(void *dst, int c, unsigned long n) {
    uint8_t *d = dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}

/* ---------------- tiny logging over the UART ---------------- */
static void putc_uart(char c) { REG32(UART_TX) = (uint32_t)c; }
static void puts_uart(const char *s) { while (*s) putc_uart(*s++); }
static void putdec(uint32_t v) {
    char buf[11]; int i = 0;
    if (v == 0) { putc_uart('0'); return; }
    while (v) { buf[i++] = (char)('0' + v % 10); v /= 10; }
    while (i--) putc_uart(buf[i]);
}

static inline uint32_t rdcycle(void) {
    uint32_t c;
    __asm__ volatile("rdcycle %0" : "=r"(c));
    return c;
}

/* ---------------- one job on the compute tile ---------------- */
static uint32_t run_job(const job_desc_t *job, uint32_t *tile_cycles) {
    uint32_t m = job->m, n = job->n, k = job->k;
    *tile_cycles = 0;

    if (m == 0 || n == 0 || k == 0)
        return JOB_STATUS_ERR_DIMS;

    uint32_t a_words = m * k, b_words = k * n, c_words = m * n;
    if (a_words + b_words + c_words > TILE_SRAM_WORDS)
        return JOB_STATUS_ERR_TOO_BIG;

    uint32_t a_off = 0, b_off = a_words, c_off = a_words + b_words;
    volatile uint32_t *sram = (volatile uint32_t *)(uintptr_t)TILE_SRAM_BASE;
    const volatile uint32_t *a = (const volatile uint32_t *)(uintptr_t)job->a_addr;
    const volatile uint32_t *b = (const volatile uint32_t *)(uintptr_t)job->b_addr;
    volatile uint32_t *c = (volatile uint32_t *)(uintptr_t)job->c_addr;

    /* "DMA in": copy operands into tile SRAM (done by the CPU in this model) */
    for (uint32_t i = 0; i < a_words; i++) sram[a_off + i] = a[i];
    for (uint32_t i = 0; i < b_words; i++) sram[b_off + i] = b[i];

    /* program and start the tile */
    REG32(TILE_M) = m;
    REG32(TILE_N) = n;
    REG32(TILE_K) = k;
    REG32(TILE_A_OFF) = a_off;
    REG32(TILE_B_OFF) = b_off;
    REG32(TILE_C_OFF) = c_off;
    REG32(TILE_CTRL)  = 1;

    /* wait for completion (an interrupt would be better: see docs/EXERCISES.md) */
    while (!(REG32(TILE_STATUS) & TILE_STATUS_DONE)) { }
    *tile_cycles = REG32(TILE_CYCLES);

    /* "DMA out": copy the result back to main memory */
    for (uint32_t i = 0; i < c_words; i++) c[i] = sram[c_off + i];
    return JOB_STATUS_OK;
}

int main(void) {
    sq_t *sq = (sq_t *)(uintptr_t)SQ_BASE;
    cq_t *cq = (cq_t *)(uintptr_t)CQ_BASE;

    puts_uart("[fw] mini-npu scheduler up, waiting for jobs\n");

    uint32_t head = 0, cq_tail = 0, jobs_done = 0;
    sq->head = 0;
    cq->tail = 0;

    for (;;) {
        uint32_t tail = sq->tail;
        if (head == tail) {
            if (sq->stop) break;          /* host said: no more work */
            continue;                     /* idle: keep polling */
        }
        barrier();

        job_desc_t job = sq->entry[head & (QUEUE_DEPTH - 1)];
        uint32_t t0 = rdcycle();
        uint32_t tile_cycles;
        uint32_t status = run_job(&job, &tile_cycles);
        uint32_t t1 = rdcycle();

        /* wait for a free completion slot (host consumes them) */
        while (cq_tail - cq->head >= QUEUE_DEPTH) { }

        cpl_t *cpl = &cq->entry[cq_tail & (QUEUE_DEPTH - 1)];
        cpl->job_id = job.job_id;
        cpl->status = status;
        cpl->cycles = t1 - t0;
        cpl->tile_cycles = tile_cycles;
        barrier();                        /* entry must be visible before tail moves */
        cq->tail = ++cq_tail;

        sq->head = ++head;                /* free the submission slot */
        jobs_done++;

        puts_uart("[fw] job "); putdec(job.job_id);
        puts_uart(" status=");  putdec(status);
        puts_uart(" cycles=");  putdec(t1 - t0);
        puts_uart(" tile_cycles="); putdec(tile_cycles);
        puts_uart("\n");
    }

    puts_uart("[fw] stop requested, jobs completed: ");
    putdec(jobs_done);
    puts_uart("\n");
    return 0;                             /* start.S writes this to SIM_EXIT */
}
