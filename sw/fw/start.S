# start.S - reset entry point of the scheduler firmware
#   1. set the stack pointer
#   2. zero the .bss section
#   3. call main()
#   4. if main ever returns, report exit code and spin

    .section .text.start
    .global _start
_start:
    li   sp, 0x00008000          # FW_STACK_TOP

    la   t0, __bss_start
    la   t1, __bss_end
1:  bgeu t0, t1, 2f
    sw   zero, 0(t0)
    addi t0, t0, 4
    j    1b
2:
    call main

    li   t0, 0x10000004          # SIM_EXIT
    sw   a0, 0(t0)
3:  j    3b
