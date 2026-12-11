/*
 * htif.c - Spike's host-target interface (HTIF), the bare-metal way.
 *
 * Spike watches two 64-bit variables found by symbol name in the ELF:
 *   tohost = (code << 1) | 1          -> end the simulation with exit code `code`
 *   tohost = address of magic_mem      -> run a system call on the host (we use write())
 * Spike answers by writing fromhost.
 */
#include "htif.h"

volatile uint64_t tohost   __attribute__((section(".tohost"), aligned(64)));
volatile uint64_t fromhost __attribute__((section(".tohost"), aligned(64)));
static volatile uint64_t magic_mem[8] __attribute__((aligned(64)));

#define SYS_write 64

static void syscall3(uint64_t n, uint64_t a0, uint64_t a1, uint64_t a2) {
    magic_mem[0] = n; magic_mem[1] = a0; magic_mem[2] = a1; magic_mem[3] = a2;
    __sync_synchronize();
    tohost = (uintptr_t)magic_mem;
    while (fromhost == 0) { }
    fromhost = 0;
    __sync_synchronize();
}

void htif_putc(char c) {
    static char ch;
    ch = c;
    syscall3(SYS_write, 1, (uintptr_t)&ch, 1);
}
void htif_puts(const char *s) { while (*s) htif_putc(*s++); }
void htif_putdec(uint32_t v) {
    char b[11]; int i = 0;
    if (!v) { htif_putc('0'); return; }
    while (v) { b[i++] = (char)('0' + v % 10); v /= 10; }
    while (i--) htif_putc(b[i]);
}
void htif_puthex(uint32_t v) {
    htif_puts("0x");
    for (int s = 28; s >= 0; s -= 4) htif_putc("0123456789abcdef"[(v >> s) & 0xF]);
}
void htif_exit(int code) { tohost = ((uint64_t)code << 1) | 1; for (;;) {} }

/* compilers may emit these for struct copies / array init */
void *memcpy(void *d, const void *s, unsigned long n) {
    uint8_t *dd = d; const uint8_t *ss = s; while (n--) *dd++ = *ss++; return d;
}
void *memset(void *d, int c, unsigned long n) {
    uint8_t *dd = d; while (n--) *dd++ = (uint8_t)c; return d;
}
