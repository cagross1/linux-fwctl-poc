# SPDX-License-Identifier: GPL-2.0
#
# Makefile for fwctl_stub — out-of-tree kernel module
#
# Prerequisites:
#   - Linux kernel >= 6.12 with CONFIG_FWCTL=m (in-tree on RHEL 10.2+)
#   - Matching kernel headers:
#       sudo apt install linux-headers-$(uname -r)   # Debian/Ubuntu
#       sudo dnf install kernel-devel                # Fedora/RHEL
#
# Build:
#   make
#
# Build against a specific kernel source tree:
#   make KDIR=/path/to/kernel/source
#
# Clean:
#   make clean

KDIR ?= /lib/modules/$(shell uname -r)/build

obj-m += fwctl_stub.o

# Include the shared uapi header from ../include/
ccflags-y := -I$(src)/../include

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

.PHONY: all clean
