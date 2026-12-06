    .section .text
    .globl _start
    .type _start,@function

.equ UART0_BASE,    0x10000000
.equ UART_THR,      0x00
.equ UART_LSR,      0x05
.equ UART_LSR_THRE, 0x20
.equ STACK_TOP,     0x861FFF00

_start:
    li      sp, STACK_TOP

    la      a0, banner
    call    uart_puts

    la      a0, msg
    call    uart_puts

idle:
    wfi
    j       idle

uart_putc:
    li      t0, UART0_BASE
1:
    lbu     t1, UART_LSR(t0)
    andi    t1, t1, UART_LSR_THRE
    beqz    t1, 1b
    sb      a0, UART_THR(t0)
    ret

uart_puts:
    mv      t0, a0
1:
    lbu     a0, 0(t0)
    beqz    a0, 2f
    addi    t0, t0, 1
    addi    sp, sp, -16
    sd      t0, 0(sp)
    sd      ra, 8(sp)
    call    uart_putc
    ld      t0, 0(sp)
    ld      ra, 8(sp)
    addi    sp, sp, 16
    j       1b
2:
    ret

.section .rodata
banner:
    .asciz  "\r\n========================================\r\n"
msg:
    .asciz  "[TRUSTED_DOMAIN] Hello from secure domain (CPU0/tdomain)!\r\n[TRUSTED_DOMAIN] UART0 test OK.\r\n[TRUSTED_DOMAIN] Entering idle loop...\r\n========================================\r\n"

    .end
