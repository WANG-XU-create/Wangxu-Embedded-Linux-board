obj-m := quard_scratch.o

KDIR ?= /home/wang/Wangxu-Embedded-Linux-board/linux/linux-6.6.164
PWD  := $(shell pwd)

ARCH := riscv
CROSS_COMPILE := /opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu-

all:
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean