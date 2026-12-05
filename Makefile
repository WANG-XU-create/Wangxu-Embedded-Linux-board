BUILDROOT_VERSION := 2025.02.1
BUILDROOT_ARCHIVE := build/buildroot-$(BUILDROOT_VERSION).tar.gz
BUILDROOT_DIR := build/buildroot-$(BUILDROOT_VERSION)
OUTPUT_DIR ?= $(CURDIR)/build/output
OUTPUT_DIR := $(abspath $(OUTPUT_DIR))
QEMU ?= qemu-system-riscv64
EXTERNAL_TREE := $(CURDIR)
DEFCONFIG := $(CURDIR)/configs/wangxu_riscv64_defconfig

.PHONY: all build configure run smoke-test clean

all: build

build: $(OUTPUT_DIR)/.config
	$(MAKE) -C $(BUILDROOT_DIR) O=$(OUTPUT_DIR) BR2_EXTERNAL=$(EXTERNAL_TREE)

configure: $(OUTPUT_DIR)/.config

$(BUILDROOT_ARCHIVE):
	mkdir -p $(@D)
	curl -fL "https://buildroot.org/downloads/buildroot-$(BUILDROOT_VERSION).tar.gz" -o $@

$(BUILDROOT_DIR)/.unpacked: $(BUILDROOT_ARCHIVE)
	mkdir -p $(BUILDROOT_DIR)
	tar -xzf $(BUILDROOT_ARCHIVE) --strip-components=1 -C $(BUILDROOT_DIR)
	touch $@

$(OUTPUT_DIR)/.config: $(BUILDROOT_DIR)/.unpacked $(DEFCONFIG) $(CURDIR)/external.desc
	mkdir -p $(OUTPUT_DIR)
	$(MAKE) -C $(BUILDROOT_DIR) O=$(OUTPUT_DIR) BR2_EXTERNAL=$(EXTERNAL_TREE) BR2_DEFCONFIG=$(DEFCONFIG) defconfig

run: build
	$(QEMU) -M virt -m 256M -bios $(OUTPUT_DIR)/images/fw_jump.bin \
		-kernel $(OUTPUT_DIR)/images/Image \
		-append "rootwait root=/dev/vda ro console=ttyS0" \
		-drive file=$(OUTPUT_DIR)/images/rootfs.ext2,format=raw,id=hd0,if=none \
		-device virtio-blk-device,drive=hd0 -nographic

smoke-test: build
	./scripts/smoke-test.sh $(OUTPUT_DIR) $(QEMU)

clean:
	rm -rf build $(OUTPUT_DIR)
