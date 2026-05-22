# SPDX-License-Identifier: GPL-2.0

# In-tree build (controlled by Kconfig)
obj-$(CONFIG_ICE_FWCTL_SHIM) += ice_fwctl_shim.o

# ---- Out-of-tree build instructions ----
# Build against a 6.12 distro kernel using include headers from this tree:
#
#   LINUX_SRC=/path/to/this/linux/repo
#   make -C /lib/modules/$(uname -r)/build M=$PWD \
#        EXTRA_CFLAGS="-I${LINUX_SRC}/include" \
#        CONFIG_ICE_FWCTL_SHIM=m
#
# ICE_PF_HW_OFFSET may need adjustment for different kernel builds.
# Verify with: bpftool btf dump file /sys/kernel/btf/ice | grep -A1 "'hw'"
