    .section .text
    .globl _start
_start:
    li      t0, 0x10000000
    li      t1, 'U'
    sb      t1, 0(t0)
    li      t1, 'B'
    sb      t1, 0(t0)
    li      t1, 'O'
    sb      t1, 0(t0)
    li      t1, 'O'
    sb      t1, 0(t0)
    li      t1, 'T'
    sb      t1, 0(t0)
    li      t1, '\r'
    sb      t1, 0(t0)
    li      t1, '\n'
    sb      t1, 0(t0)
1:  j       1b