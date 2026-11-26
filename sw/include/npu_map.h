/*
 * npu_map.h - single source of truth for the mini-NPU memory map and queues.
 *
 * Shared by the RISC-V firmware (C) and the host harness (C++), the same way a
 * real SoC shares a register/ABI header between firmware and driver.
 */
#ifndef NPU_MAP_H
#define NPU_MAP_H

#include <stdint.h>

/* ---------------- Main RAM (256 KiB) ---------------- */
#define RAM_BASE        0x00000000u
#define RAM_SIZE        0x00040000u

/* Firmware code/data live at 0x0000..0x5FFF, stack grows down from 0x8000. */
#define FW_STACK_TOP    0x00008000u

/* Submission / completion queues shared by host and firmware. */
#define SQ_BASE         0x00008000u
#define CQ_BASE         0x00008800u
#define QUEUE_DEPTH     16u               /* must be a power of two */

/* Host-owned data buffers (matrices A, B, C) */
#define DATA_BASE       0x00009000u
#define DATA_END        RAM_SIZE

/* ---------------- Simple MMIO devices ---------------- */
#define UART_TX         0x10000000u       /* write a byte -> printed by the simulator */
#define SIM_EXIT        0x10000004u       /* write exit code -> simulation stops */

/* ---------------- NPU compute tile ---------------- */
#define TILE_BASE       0x20000000u
#define TILE_CTRL       (TILE_BASE + 0x00u)  /* write 1 = start */
#define TILE_STATUS     (TILE_BASE + 0x04u)  /* bit0 = busy, bit1 = done */
#define TILE_M          (TILE_BASE + 0x08u)
#define TILE_N          (TILE_BASE + 0x0Cu)
#define TILE_K          (TILE_BASE + 0x10u)
#define TILE_A_OFF      (TILE_BASE + 0x14u)  /* word offsets inside tile SRAM */
#define TILE_B_OFF      (TILE_BASE + 0x18u)
#define TILE_C_OFF      (TILE_BASE + 0x1Cu)
#define TILE_CYCLES     (TILE_BASE + 0x20u)  /* cycles spent in last job */

#define TILE_STATUS_BUSY 0x1u
#define TILE_STATUS_DONE 0x2u

/* Tile-local SRAM, mapped so the scheduler can fill and drain it. */
#define TILE_SRAM_BASE  0x20010000u
#define TILE_SRAM_WORDS 1024u             /* 4 KiB */

/* ---------------- Queue structures ---------------- */
/* One job = C[M][N] = A[M][K] x B[K][N], int32 values, row-major. */
typedef struct {
    uint32_t job_id;
    uint32_t m, n, k;
    uint32_t a_addr;   /* byte address in main RAM */
    uint32_t b_addr;
    uint32_t c_addr;
    uint32_t flags;    /* reserved for exercises */
} job_desc_t;          /* 32 bytes */

/* Submission queue: host writes entries then bumps tail, firmware bumps head. */
typedef struct {
    volatile uint32_t head;   /* owned by firmware */
    volatile uint32_t tail;   /* owned by host */
    volatile uint32_t stop;   /* host sets 1 when no more work is coming */
    volatile uint32_t pad;
    job_desc_t entry[QUEUE_DEPTH];
} sq_t;

typedef struct {
    uint32_t job_id;
    uint32_t status;   /* see JOB_STATUS_* */
    uint32_t cycles;   /* firmware-measured cycles for the whole job */
    uint32_t tile_cycles;
} cpl_t;               /* 16 bytes */

/* Completion queue: firmware writes entries then bumps tail, host bumps head. */
typedef struct {
    volatile uint32_t head;   /* owned by host */
    volatile uint32_t tail;   /* owned by firmware */
    volatile uint32_t pad0;
    volatile uint32_t pad1;
    cpl_t entry[QUEUE_DEPTH];
} cq_t;

#define JOB_STATUS_OK          0u
#define JOB_STATUS_ERR_TOO_BIG 1u   /* A+B+C do not fit in tile SRAM */
#define JOB_STATUS_ERR_DIMS    2u   /* a dimension is zero */

/* Byte offsets used by the host, which cannot use C pointers into sim RAM. */
#define SQ_HEAD_OFF     0x00u
#define SQ_TAIL_OFF     0x04u
#define SQ_STOP_OFF     0x08u
#define SQ_ENTRY_OFF    0x10u
#define CQ_HEAD_OFF     0x00u
#define CQ_TAIL_OFF     0x04u
#define CQ_ENTRY_OFF    0x10u

#endif /* NPU_MAP_H */
