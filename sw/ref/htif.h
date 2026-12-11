/* htif.h - minimal output/exit for programs running on Spike (bare metal, no proxy kernel) */
#ifndef HTIF_H
#define HTIF_H
#include <stdint.h>

void htif_putc(char c);
void htif_puts(const char *s);
void htif_putdec(uint32_t v);
void htif_puthex(uint32_t v);
void htif_exit(int code) __attribute__((noreturn));

#endif
