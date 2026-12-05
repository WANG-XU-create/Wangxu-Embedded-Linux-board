    .section .text
    .globl _start
    .type _start,@function

# Memory layout constants
.equ PFLASH_BASE,       0x20000000
.equ DDR_BASE,          0x80000000

.equ OPENSBI_PFLASH_OFF, 0x1000
.equ OPENSBI_COPY_SIZE,  0x80000
.equ OPENSBI_DDR_ADDR,   0x80000000

.equ DTB_PFLASH_OFF,     0x81000
.equ DTB_COPY_SIZE,      0x4000
.equ DTB_DDR_ADDR,       0x81000000

.equ TD_PFLASH_OFF,      0x85000
.equ TD_COPY_SIZE,       0x1000
.equ TD_DDR_ADDR,        0x81004000

.equ STACK_TOP,          0x80080000

_start:
    csrr    a0, mhartid
    li      t0, 0x0
    beq     a0, t0, _core0
_hang:
    wfi
    j       _hang

_core0:
    # set up stack at top of early DDR
    li      sp, STACK_TOP

    # clear bss (if any)
    # ... skipped for now (no bss in this tiny loader) ...

    # copy OpenSBI from pflash to DDR
    li      a0, PFLASH_BASE + OPENSBI_PFLASH_OFF
    li      a1, OPENSBI_DDR_ADDR
    li      a2, OPENSBI_COPY_SIZE
    call    memcpy

    # copy DTB from pflash to DDR
    li      a0, PFLASH_BASE + DTB_PFLASH_OFF
    li      a1, DTB_DDR_ADDR
    li      a2, DTB_COPY_SIZE
    call    memcpy

    # copy trusted_domain from pflash to tmem
    li      a0, PFLASH_BASE + TD_PFLASH_OFF
    li      a1, TD_DDR_ADDR
    li      a2, TD_COPY_SIZE
    call    memcpy

    # print BL1 done banner
    li      t0, 0x100
    slli    t0, t0, 20
    li      t1, 'B'
    sb      t1, 0(t0)
    li      t1, 'L'
    sb      t1, 0(t0)
    li      t1, '1'
    sb      t1, 0(t0)
    li      t1, ':'
    sb      t1, 0(t0)
    li      t1, ' '
    sb      t1, 0(t0)
    li      t1, 'j'
    sb      t1, 0(t0)
    li      t1, 'u'
    sb      t1, 0(t0)
    li      t1, 'm'
    sb      t1, 0(t0)
    li      t1, 'p'
    sb      t1, 0(t0)
    li      t1, ' '
    sb      t1, 0(t0)
    li      t1, 'O'
    sb      t1, 0(t0)
    li      t1, 'p'
    sb      t1, 0(t0)
    li      t1, 'e'
    sb      t1, 0(t0)
    li      t1, 'n'
    sb      t1, 0(t0)
    li      t1, 'S'
    sb      t1, 0(t0)
    li      t1, 'B'
    sb      t1, 0(t0)
    li      t1, 'I'
    sb      t1, 0(t0)
    li      t1, '\n'
    sb      t1, 0(t0)
    li      t1, '\r'
    sb      t1, 0(t0)

    # jump to OpenSBI
    # a0 = hartid, a1 = DTB address (for fw_jump)
    csrr    a0, mhartid
    li      a1, DTB_DDR_ADDR
    li      t0, OPENSBI_DDR_ADDR
    jr      t0

# memcpy(dst, src, size)
# a0 = src, a1 = dst, a2 = size (bytes)
memcpy:
    beqz    a2, memcpy_done
    li      t2, 0
memcpy_loop:
    lbu     t3, 0(a0)
    sb      t3, 0(a1)
    addi    a0, a0, 1
    addi    a1, a1, 1
    addi    t2, t2, 1
    bltu    t2, a2, memcpy_loop
memcpy_done:
    ret

    .end
