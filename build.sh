SHELL_FOLDER=$(cd "$(dirname "$0")";pwd)

cd $SHELL_FOLDER/qemu-8.0.0
if [ ! -d "$SHELL_FOLDER/output/qemu" ]; then
./configure --prefix=$SHELL_FOLDER/output/qemu --target-list=riscv64-softmmu --enable-gtk --enable-virtfs --disable-gio
fi
make -j16
make install
cd $SHELL_FOLDER

CROSS_PREFIX=/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu
if [ ! -d "$SHELL_FOLDER/output/lowlevelboot" ]; then
mkdir $SHELL_FOLDER/output/lowlevelboot
fi
cd $SHELL_FOLDER/output/lowlevelboot

echo "=== Building BL1 (lowlevelboot) ==="
# assemble startup.s
${CROSS_PREFIX}-as -march=rv64imac_zicsr -mabi=lp64 startup.s -o startup.o
# link with boot.lds
${CROSS_PREFIX}-ld -T boot.lds startup.o -o lowlevel_fw.elf
# generate disassembly
${CROSS_PREFIX}-objdump -d lowlevel_fw.elf > lowlevel_fw.lst
# convert to raw binary
${CROSS_PREFIX}-objcopy -O binary lowlevel_fw.elf bl1.bin

echo "=== Building DTB ==="
# compile device tree (dts in opensbi/, output dtb here for assembly)
dtc -I dts -O dtb $SHELL_FOLDER/output/opensbi/quard_star.dts -o quard_star.dtb 2>/dev/null || \
    (${CROSS_PREFIX}-gcc -E -P -x c -o quard_star.tmp.dts $SHELL_FOLDER/output/opensbi/quard_star.dts && \
     dtc -I dts -O dtb quard_star.tmp.dts -o quard_star.dtb)

echo "=== Building OpenSBI ==="
# build OpenSBI for quard-star (generic platform, FW_JUMP)
cd $SHELL_FOLDER/output/opensbi
make CROSS_COMPILE=${CROSS_PREFIX}- \
     PLATFORM=generic \
     FW_JUMP=y \
     FW_JUMP_ADDR=0x80200000 \
     FW_JUMP_FDT_ADDR=0x81000000 \
     PLATFORM_RISCV_XLEN=64 \
     -j$(nproc) 2>&1 | tail -3
cp build/platform/generic/firmware/fw_jump.bin $SHELL_FOLDER/output/lowlevelboot/opensbi.bin
cd $SHELL_FOLDER/output/lowlevelboot

echo "=== Building trusted_domain ==="
mkdir -p $SHELL_FOLDER/output/trusted_domain
cd $SHELL_FOLDER/output/trusted_domain
${CROSS_PREFIX}-as -march=rv64imac_zicsr -mabi=lp64 startup.s -o startup.o
${CROSS_PREFIX}-ld -T link.lds startup.o -o trusted_domain.elf
${CROSS_PREFIX}-objdump -d trusted_domain.elf > trusted_domain.lst
${CROSS_PREFIX}-objcopy -O binary trusted_domain.elf trusted_domain.bin
cd $SHELL_FOLDER/output/lowlevelboot

echo "=== Assembling firmware image ==="
# Create padded BL1 (4KB)
dd if=/dev/zero of=bl1_pad.bin bs=1k count=4 2>/dev/null
dd if=bl1.bin of=bl1_pad.bin conv=notrunc 2>/dev/null

# Create padded OpenSBI (512KB)
dd if=/dev/zero of=opensbi_pad.bin bs=1k count=512 2>/dev/null
dd if=opensbi.bin of=opensbi_pad.bin conv=notrunc 2>/dev/null

# Create padded DTB (16KB)
dd if=/dev/zero of=dtb_pad.bin bs=1k count=16 2>/dev/null
dd if=quard_star.dtb of=dtb_pad.bin conv=notrunc 2>/dev/null

# Create padded trusted_domain (4KB)
dd if=/dev/zero of=td_pad.bin bs=1k count=4 2>/dev/null
dd if=$SHELL_FOLDER/output/trusted_domain/trusted_domain.bin of=td_pad.bin conv=notrunc 2>/dev/null

# Create 32MB pflash image and insert components at correct offsets
# BL1:             offset 0KB   (seek=0)
# OpenSBI:         offset 4KB   (seek=4)
# DTB:             offset 516KB (seek=516)
# trusted_domain:  offset 532KB (seek=532)
rm -f fw.bin
dd of=fw.bin bs=1M count=32 if=/dev/zero 2>/dev/null
dd of=fw.bin bs=1k conv=notrunc seek=0   if=bl1_pad.bin 2>/dev/null
dd of=fw.bin bs=1k conv=notrunc seek=4   if=opensbi_pad.bin 2>/dev/null
dd of=fw.bin bs=1k conv=notrunc seek=516 if=dtb_pad.bin 2>/dev/null
dd of=fw.bin bs=1k conv=notrunc seek=532 if=td_pad.bin 2>/dev/null

# cleanup temp files
rm -f bl1_pad.bin opensbi_pad.bin dtb_pad.bin td_pad.bin startup.o quard_star.tmp.dts

echo "Build complete: fw.bin ($(stat -c%s fw.bin) bytes)"
