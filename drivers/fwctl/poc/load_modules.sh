#!/bin/bash
set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

echo "=== Loading FWCTL ieth driver (shim mode) ==="
echo "Kernel: $(uname -r)"

# Unload ieth_fwctl if already loaded
if lsmod | grep -q ieth_fwctl; then
    echo "Unloading ieth_fwctl..."
    rmmod ieth_fwctl
fi

# Unload shim if already loaded
if lsmod | grep -q ice_fwctl_shim; then
    echo "Unloading ice_fwctl_shim..."
    rmmod ice_fwctl_shim
fi

# Load fwctl core (from distro kernel - 6.12 version)
if ! lsmod | grep -q "^fwctl "; then
    echo "Loading fwctl core..."
    modprobe fwctl
    sleep 1
fi
echo "fwctl core: $(lsmod | grep '^fwctl ' || echo 'loaded via built-in')"

# Load the ice.fwctl shim (creates the auxiliary device)
# Build: make -C /lib/modules/$(uname -r)/build M=$SCRIPT_DIR \
#              EXTRA_CFLAGS="-I<linux-src>/include" CONFIG_ICE_FWCTL_SHIM=m
SHIM_KO="$SCRIPT_DIR/ice_fwctl_shim.ko"
if [ ! -f "$SHIM_KO" ]; then
    echo "ERROR: ice_fwctl_shim.ko not found."
    echo "Build with: make -C /lib/modules/\$(uname -r)/build M=$SCRIPT_DIR CONFIG_ICE_FWCTL_SHIM=m"
    exit 1
fi
echo "Loading ice_fwctl_shim..."
insmod "$SHIM_KO"
sleep 1

echo ""
echo "=== Auxiliary devices after shim load ==="
ls -la /sys/bus/auxiliary/devices/ 2>/dev/null | grep -E "fwctl|ieth" || echo "No ice.fwctl aux device found"

# Load ieth_fwctl aux driver
# Build: make -C /lib/modules/$(uname -r)/build M=<linux-src>/drivers/fwctl/ieth \
#              EXTRA_CFLAGS="-I<linux-src>/include" CONFIG_FWCTL_IETH=m
IETH_KO=$(find "$(dirname "$SCRIPT_DIR")" -name ieth_fwctl.ko 2>/dev/null | head -1)
if [ -z "$IETH_KO" ]; then
    echo "ERROR: ieth_fwctl.ko not found."
    echo "Build with: make -C /lib/modules/\$(uname -r)/build M=<linux-src>/drivers/fwctl/ieth CONFIG_FWCTL_IETH=m"
    exit 1
fi
echo "Loading ieth_fwctl..."
insmod "$IETH_KO"
sleep 1

echo ""
echo "=== Verification ==="
echo "Loaded modules:"
lsmod | grep -E "fwctl|ieth"

echo ""
echo "fwctl devices:"
ls -la /dev/fwctl/ 2>/dev/null || echo "No /dev/fwctl devices found"

echo ""
echo "Auxiliary devices:"
ls -la /sys/bus/auxiliary/devices/ 2>/dev/null

echo ""
echo "Recent dmesg:"
dmesg | tail -20 | grep -E "fwctl|ieth|shim"

echo ""
if ls /dev/fwctl/fwctl* 2>/dev/null | grep -q .; then
    echo "SUCCESS: /dev/fwctl device(s) created:"
    ls -la /dev/fwctl/
else
    echo "FAILED: No /dev/fwctl devices found"
    echo "Check: dmesg | grep -E 'fwctl|ieth'"
    exit 1
fi
