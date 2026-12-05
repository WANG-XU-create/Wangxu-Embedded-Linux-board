#!/bin/sh

set -eu

output_dir=${1:-build/output}
qemu=${2:-qemu-system-riscv64}
timeout_seconds=${QEMU_TIMEOUT:-30}
firmware="$output_dir/images/fw_jump.bin"
kernel="$output_dir/images/Image"
rootfs="$output_dir/images/rootfs.ext2"
marker="embedded-linux: application service started"

if ! command -v "$qemu" >/dev/null 2>&1; then
	echo "QEMU executable not found: $qemu" >&2
	exit 1
fi

for image in "$firmware" "$kernel" "$rootfs"; do
	if [ ! -f "$image" ]; then
		echo "Required image not found: $image" >&2
		exit 1
	fi
done

log=$(mktemp)
trap 'rm -f "$log"' EXIT HUP INT TERM

set +e
timeout "$timeout_seconds" "$qemu" \
	-M virt -m 256M -bios "$firmware" -kernel "$kernel" \
	-append "rootwait root=/dev/vda ro console=ttyS0" \
	-drive "file=$rootfs,format=raw,id=hd0,if=none" \
	-device virtio-blk-device,drive=hd0 -nographic >"$log" 2>&1
set -e

if ! grep -Fq "$marker" "$log"; then
	cat "$log" >&2
	echo "Linux did not reach the application service" >&2
	exit 1
fi

echo "QEMU boot smoke test passed"
