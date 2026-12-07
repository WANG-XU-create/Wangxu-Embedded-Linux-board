#!/bin/sh
SHELL_FOLDER=$(cd "$(dirname "$0")";pwd)

update_rootfs()
{
    set -e

    PROJECT="$SHELL_FOLDER"
    ROOTFS="$PROJECT/output/rootfs"
    BOOT="$PROJECT/output/lowlevelboot"
    FW="$BOOT/fw_uboot.bin"

    [ -d "$ROOTFS" ] || { echo "ERROR: missing $ROOTFS"; return 1; }
    [ -f "$BOOT/boot.cmd" ] || { echo "ERROR: missing $BOOT/boot.cmd"; return 1; }
    [ -f "$PROJECT/u-boot-v2022.07/tools/mkimage" ] || {
        echo "ERROR: missing mkimage"; return 1; }
    [ -f "$FW" ] || { echo "ERROR: missing $FW"; return 1; }
    [ "$(stat -c %s "$FW")" -eq 33554432 ] || {
        echo "ERROR: $FW is not 32MB"; return 1; }

    echo "=== Updating rootfs/initramfs ==="

    cd "$ROOTFS"
    find . | cpio -o -H newc > "$PROJECT/output/rootfs.cpio" || return 1
    gzip -9 -f "$PROJECT/output/rootfs.cpio" || return 1

    SIZE=$(stat -c %s "$PROJECT/output/rootfs.cpio.gz")
    SIZE_HEX=$(printf '0x%x' "$SIZE")
    echo "initrd size: $SIZE bytes ($SIZE_HEX)"

    if [ "$SIZE" -gt $((6 * 1024 * 1024)) ]; then
        echo "ERROR: initramfs exceeds 6MB pflash slot"
        return 1
    fi

    cd "$BOOT"
    sed -i "s/^setenv initrd_size .*/setenv initrd_size $SIZE_HEX/" boot.cmd
    grep '^setenv initrd_size' boot.cmd

    "$PROJECT/u-boot-v2022.07/tools/mkimage" \
        -A riscv -O linux -T script -C none \
        -n "Quard-Star boot" \
        -d boot.cmd boot.scr || return 1

    dd if=boot.scr of=fw_uboot.bin \
       conv=notrunc bs=1k seek=$((0x1F00000/1024))
    dd if="$PROJECT/output/rootfs.cpio.gz" of=fw_uboot.bin \
       conv=notrunc bs=1M seek=25

    echo "=== rootfs update complete ==="
    echo "Run: $PROJECT/run.sh"
}

case "$1" in
    rootfs)
        update_rootfs || exit 1
        exit 0
        ;;
    "")
        # 不带参数：继续执行原有完整构建
        ;;
    *)
        echo "Usage: $0 [rootfs]"
        exit 1
        ;;
esac

# 下面是原有构建逻辑，保持不变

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
