# Wangxu Embedded Linux Board

This repository builds a small RISC-V embedded Linux system and boots it on
QEMU's built-in `virt` machine. Buildroot builds the cross-toolchain, Linux
kernel, OpenSBI firmware, and root filesystem from source. The root filesystem
includes a boot-time application service that prints a readiness message to the
serial console.

## Requirements

Install `make`, `curl`, `tar`, `timeout` (GNU coreutils), a C/C++ toolchain, and
the host packages required by
[Buildroot](https://buildroot.org/downloads/manual/manual.html#requirement).
To run the board, also install QEMU with `qemu-system-riscv64` (QEMU 7.0 or
newer recommended). The first build downloads source archives and can take
significant time and disk space.

## Build and boot

```sh
make build
make run
```

`make run` starts QEMU in the foreground; use `Ctrl-A X` to exit. To run the
serial boot smoke test instead:

```sh
make smoke-test
```

The test runs QEMU for up to 30 seconds and passes if the application service's
readiness message appears on the serial console. Set `QEMU` to use a
non-default QEMU executable, or `OUTPUT_DIR` to use another Buildroot output
directory.

## Boot path

The simulated board is QEMU's RISC-V `virt` machine, which supplies the CPU,
memory, interrupt controller, UART, and virtio block device. The guest starts
at the machine reset vector in OpenSBI firmware. OpenSBI initializes the
machine-mode environment and hands execution to the Linux kernel in
supervisor mode. Linux mounts the Buildroot ext2 image from `/dev/vda`, starts
BusyBox init, and runs `/etc/init.d/S99board-service`. Its message is visible
through the emulated UART on the host terminal.

The Buildroot configuration and firmware/kernel versions are pinned in
`configs/wangxu_riscv64_defconfig`; Buildroot itself is pinned in the
Makefile. This is a reproducible built-in-machine baseline, not a custom QEMU
device model. It provides a starting point for studying the boot stages and
adding board-specific hardware models or services.

## Useful targets

| Target | Description |
| --- | --- |
| `make build` | Download Buildroot and build firmware, kernel, and root filesystem |
| `make run` | Boot the built images on QEMU's RISC-V `virt` machine |
| `make smoke-test` | Verify that Linux reaches the application service |
| `make clean` | Remove the Buildroot download, source tree, and output |

Build artifacts are kept under `build/`.
