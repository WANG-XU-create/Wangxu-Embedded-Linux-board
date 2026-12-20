#!/bin/sh
SHELL_FOLDER=$(cd "$(dirname "$0")"; pwd)

$SHELL_FOLDER/output/qemu/bin/qemu-system-riscv64 \
  -M quard-star \
  -m 512M \
  -smp 8 \
  -drive if=pflash,bus=0,unit=0,format=raw,file=$SHELL_FOLDER/output/lowlevelboot/fw_uboot.bin \
  -drive if=none,id=hd0,format=raw,file=$SHELL_FOLDER/output/rootfs.ext4 \
  -device virtio-blk-device,drive=hd0 \
  -global virtio-mmio.force-legacy=false \
  -qmp unix:/tmp/quard-qmp.sock,server=on,wait=off \
  -display none \
  -serial mon:stdio \
  -serial file:/tmp/uart1.log \
  -serial file:/tmp/uart2.log \
  --parallel none
