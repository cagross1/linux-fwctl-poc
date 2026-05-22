# WSL Agent Guide: FWCTL Driver Deployment to Remote System

## Overview

This guide is for an AI agent working in a WSL environment to deploy ice/ixd drivers with FWCTL_IETH support to a remote Linux test system.

## Remote System Information

| Parameter | Value |
|-----------|-------|
| **Hostname/IP** | 10.166.14.36 |
| **Username** | root |
| **Password** | berta |
| **OS** | Rocky Linux (RHEL-based) |
| **Kernel** | 6.12.0+ (fwctl support built-in) |
| **Test Device** | E835-CC QSFP NIC at BDF 0000:45:00.0 |
| **Device ID** | 0x1249 |
| **Destination Path** | /root/ice-driver-fwctl |
| **TSDK Path** | /root/tsdk |

## Prerequisites in WSL

Verify you have:
```bash
# Check SSH client
which ssh scp

# Check you're in the driver source directory
ls -la | grep -E "ice|Makefile|Kconfig"

# Verify FWCTL_IETH files exist
find . -name "*fwctl*" -o -name "*ieth*"
```

Expected files in your WSL driver source:
- Ice base driver: `ice/*.c`, `ice/*.h`
- Auxiliary driver: `ice_cnic_aux.c` or `ice_fwctl.c` or similar
- UAPI header: `include/uapi/linux/fwctl_ieth.h` (or similar path)
- Build files: `Kconfig`, `Makefile`

## Step 1: Prepare Driver Source

### 1.1 Verify FWCTL_IETH Configuration

Check that Kconfig has the FWCTL_IETH option:

```bash
grep -r "FWCTL_IETH" Kconfig || echo "FWCTL_IETH not found in Kconfig"
```

Expected content (example):
```kconfig
config FWCTL_IETH
    tristate "Firmware Control for Intel Ethernet devices"
    depends on FWCTL
    help
      Support for fwctl interface on Intel Ethernet devices.
```

### 1.2 Check for Proper Guards

Verify that fwctl code has guards:

```bash
# Check for guards in source files
grep -r "CONFIG_FWCTL_IETH" --include="*.c" --include="*.h" .
```

Expected pattern:
```c
#ifdef CONFIG_FWCTL_IETH
    // fwctl registration code
#endif
```

If guards are missing, this is an open issue mentioned in the integration requirements.

### 1.3 Identify UAPI Header Location

Find the production UAPI header:

```bash
find . -name "fwctl_ieth.h" -o -name "fwctl*.h" | grep -v ".git"
```

Common locations:
- `include/uapi/linux/fwctl_ieth.h`
- `include/linux/fwctl_ieth_uapi.h`
- `uapi/fwctl_ieth.h`

Record the path for Step 5 (copy to TSDK).

## Step 2: Create Deployment Package

### 2.1 Create a Clean Build Package

```bash
# Create a staging directory
mkdir -p /tmp/ice-fwctl-deploy
cd /tmp/ice-fwctl-deploy

# Copy necessary files (adjust paths as needed)
# Option A: Copy entire driver source
cp -r <your_driver_source_path>/* .

# Option B: Copy only necessary files (more selective)
mkdir -p ice include/uapi/linux aux
cp <source>/ice/*.{c,h} ice/
cp <source>/ice_cnic_aux.c aux/ # or whatever the aux driver is named
cp <source>/include/uapi/linux/fwctl_ieth.h include/uapi/linux/
cp <source>/Makefile <source>/Kconfig .

# Verify contents
ls -R
```

### 2.2 Create Build Script

Create a helper script for the remote system:

```bash
cat > build_and_load.sh << 'EOF'
#!/bin/bash
set -e

echo "=== Building ice driver with FWCTL_IETH support ==="

# Check kernel version
echo "Kernel version: $(uname -r)"

# Check if fwctl is available
if ! modinfo fwctl &>/dev/null; then
    echo "WARNING: fwctl module not found. Kernel may not support fwctl."
    echo "Required: kernel >= 6.12"
fi

# Build modules
echo "Building modules..."
make -C /lib/modules/$(uname -r)/build M=$(pwd) modules

# Check build results
echo ""
echo "=== Build Results ==="
ls -lh *.ko 2>/dev/null || echo "No .ko files found!"

echo ""
echo "Built modules:"
find . -name "*.ko" -type f

echo ""
echo "=== To load modules, run: ==="
echo "  sudo bash load_modules.sh"
EOF

chmod +x build_and_load.sh
```

### 2.3 Create Module Load Script

```bash
cat > load_modules.sh << 'EOF'
#!/bin/bash

echo "=== Loading ice driver with FWCTL support ==="

# Unload existing ice driver
echo "Unloading existing ice driver..."
modprobe -r ice 2>/dev/null || true
sleep 1

# Load fwctl core
echo "Loading fwctl core..."
modprobe fwctl || {
    echo "ERROR: Cannot load fwctl. Kernel may not support it."
    exit 1
}

# Load new ice base driver
echo "Loading ice base driver..."
ICE_KO=$(find . -name "ice.ko" -type f | head -1)
if [ -z "$ICE_KO" ]; then
    echo "ERROR: ice.ko not found"
    exit 1
fi
insmod "$ICE_KO" || {
    echo "ERROR: Failed to load ice.ko"
    exit 1
}

# Wait for device to initialize
sleep 2

# Check for auxiliary devices
echo "Checking for auxiliary devices..."
ls -la /sys/bus/auxiliary/devices/ 2>/dev/null || echo "No auxiliary devices found"

# Load auxiliary driver (if separate module)
AUX_KO=$(find . -name "*aux*.ko" -o -name "*fwctl*.ko" -o -name "*cnic*.ko" | head -1)
if [ -n "$AUX_KO" ]; then
    echo "Loading auxiliary driver: $AUX_KO"
    insmod "$AUX_KO" || {
        echo "WARNING: Failed to load auxiliary driver"
    }
else
    echo "No separate auxiliary driver found (may be built into ice.ko)"
fi

# Wait for fwctl device
sleep 2

# Check results
echo ""
echo "=== Verification ==="
echo "fwctl devices:"
ls -la /dev/fwctl/ 2>/dev/null || echo "No /dev/fwctl devices found!"

echo ""
echo "Loaded modules:"
lsmod | grep -E "fwctl|ice"

echo ""
echo "Recent kernel messages:"
dmesg | tail -20 | grep -E "fwctl|ice"

echo ""
if [ -e /dev/fwctl/fwctl0 ]; then
    echo "✓ SUCCESS: /dev/fwctl/fwctl0 created"
else
    echo "✗ FAILED: /dev/fwctl/fwctl0 not found"
    exit 1
fi
EOF

chmod +x load_modules.sh
```

## Step 3: Transfer Files to Remote System

### 3.1 Test SSH Connectivity

```bash
# Test connection (will prompt for password: berta)
ssh root@10.166.14.36 "uname -a"
```

Expected output: Rocky/RHEL system with kernel 6.12+

### 3.2 Create Remote Directory

```bash
ssh root@10.166.14.36 "mkdir -p /root/ice-driver-fwctl"
```

### 3.3 Copy Deployment Package

```bash
# From your staging directory
cd /tmp/ice-fwctl-deploy

# Copy all files
scp -r ./* root@10.166.14.36:/root/ice-driver-fwctl/

# Verify
ssh root@10.166.14.36 "ls -la /root/ice-driver-fwctl/"
```

## Step 4: Build and Load on Remote System

### 4.1 Build Modules

```bash
ssh root@10.166.14.36 << 'REMOTE'
cd /root/ice-driver-fwctl
bash build_and_load.sh
REMOTE
```

Expected output:
- Successful compilation
- List of .ko files (ice.ko, possibly ice_cnic_aux.ko)

### 4.2 Load Modules

```bash
ssh root@10.166.14.36 << 'REMOTE'
cd /root/ice-driver-fwctl
sudo bash load_modules.sh
REMOTE
```

Expected output:
```
✓ SUCCESS: /dev/fwctl/fwctl0 created
```

### 4.3 Verify Device Creation

```bash
ssh root@10.166.14.36 "ls -la /dev/fwctl/"
```

Expected output:
```
crw------- 1 root root 10, 58 <date> fwctl0
```

## Step 5: Copy UAPI Header to TSDK

The TSDK repository needs the production UAPI header for integration.

### 5.1 From WSL to Remote System (already done in Step 3)

The header is already on the remote system at:
`/root/ice-driver-fwctl/include/uapi/linux/fwctl_ieth.h`

### 5.2 From WSL to TSDK Windows Path

TSDK is mounted at Windows path. Copy the header:

```bash
# Find the TSDK mount point (usually /mnt/c/Users/...)
TSDK_PATH="/mnt/c/Users/cagross/OneDrive - Intel Corporation/Documents/Code/libraries.network.ethernet.tools.sdk"

# Copy UAPI header
cp include/uapi/linux/fwctl_ieth.h "$TSDK_PATH/fwctl-poc/include/"

# Verify
ls -la "$TSDK_PATH/fwctl-poc/include/fwctl_ieth.h"
```

## Step 6: Test FWCTL Interface

### 6.1 Basic Device Info Test

```bash
ssh root@10.166.14.36 << 'REMOTE'
cd /root/tsdk/fwctl-poc/userspace

# Rebuild tool if needed
make clean && make

# Test FWCTL_INFO ioctl
sudo ./fwctl_tool info
REMOTE
```

Expected: Device information (will differ from stub values)

### 6.2 Test RPC Command (if tool supports fwctl_rpc_ieth)

Note: The POC tool uses stub interface. For production testing, you may need to modify the tool or use a different test program.

```bash
ssh root@10.166.14.36 << 'REMOTE'
# Check what opcodes are supported
# This requires knowing the device-specific info structure
# See fwctl_ieth.h for details

# Example test (adjust based on actual UAPI)
# sudo ./fwctl_tool rpc --opcode 0x<XXXX>
REMOTE
```

## Step 7: Document Results

### 7.1 Capture System State

```bash
ssh root@10.166.14.36 << 'REMOTE' > deployment_results.txt
echo "=== Deployment Results ==="
echo "Date: $(date)"
echo ""

echo "=== Kernel Version ==="
uname -a
echo ""

echo "=== Loaded Modules ==="
lsmod | grep -E "fwctl|ice"
echo ""

echo "=== fwctl Devices ==="
ls -la /dev/fwctl/
echo ""

echo "=== ice Network Devices ==="
ls -la /sys/class/net/ | grep -v "lo\|enp"
echo ""

echo "=== PCI Devices (E835) ==="
lspci -d 8086:1249 -vv | head -50
echo ""

echo "=== Auxiliary Devices ==="
ls -la /sys/bus/auxiliary/devices/ 2>/dev/null || echo "None"
echo ""

echo "=== Recent Kernel Messages ==="
dmesg | tail -50 | grep -E "fwctl|ice"
REMOTE

cat deployment_results.txt
```

### 7.2 Report Status

Create a summary of what was accomplished:

```bash
cat > DEPLOYMENT_STATUS.md << EOF
# FWCTL Driver Deployment Status

**Date**: $(date)
**Deployed by**: WSL Agent
**Target System**: root@10.166.14.36

## Summary

- [ ] Driver source copied to remote system
- [ ] Modules built successfully
- [ ] ice.ko loaded without errors
- [ ] Auxiliary driver loaded (if separate)
- [ ] /dev/fwctl/fwctl0 device created
- [ ] FWCTL_INFO ioctl tested
- [ ] FWCTL_RPC tested (if applicable)
- [ ] UAPI header copied to TSDK

## Built Modules

\`\`\`
# List .ko files and sizes
$(ssh root@10.166.14.36 "ls -lh /root/ice-driver-fwctl/*.ko 2>/dev/null || echo 'No modules found'")
\`\`\`

## Device Status

\`\`\`
$(ssh root@10.166.14.36 "ls -la /dev/fwctl/ 2>/dev/null || echo 'No fwctl devices'")
\`\`\`

## Issues Encountered

<!-- AI: Document any errors or warnings here -->

## Next Steps

- Test specific firmware opcodes
- Integrate with TSDK libraries
- Add opcode validation (currently missing per dev team)
- Verify descriptor handling (libie_aq_desc for ice)

## Files Location

- **Remote system**: /root/ice-driver-fwctl/
- **TSDK UAPI header**: fwctl-poc/include/fwctl_ieth.h
- **Build logs**: /root/ice-driver-fwctl/build.log (if created)

EOF

cat DEPLOYMENT_STATUS.md
```

## Troubleshooting

### Issue: fwctl module not found

```bash
# Check kernel version
ssh root@10.166.14.36 "uname -r"
# Must be >= 6.12

# Check if fwctl is available
ssh root@10.166.14.36 "modinfo fwctl"
```

**Solution**: Kernel may need upgrade or CONFIG_FWCTL=m may not be set.

### Issue: Build fails with missing headers

```bash
# Check kernel headers
ssh root@10.166.14.36 "ls /lib/modules/\$(uname -r)/build"
```

**Solution**: Install kernel-devel package:
```bash
ssh root@10.166.14.36 "dnf install kernel-devel"
```

### Issue: ice.ko fails to load

```bash
# Check dmesg for errors
ssh root@10.166.14.36 "dmesg | tail -30"
```

Common causes:
- Symbol conflicts with old ice driver
- Missing dependencies
- CONFIG_FWCTL_IETH guards missing (driver may not compile correctly)

**Solution**: Check guards, rebuild, or unload all ice-related modules first.

### Issue: /dev/fwctl/fwctl0 not created

Possible causes:
1. **Auxiliary device not created**: Check `ls /sys/bus/auxiliary/devices/`
2. **Auxiliary driver not loaded**: Verify separate .ko loaded or built into ice
3. **fwctl registration failed**: Check dmesg for "fwctl" errors

```bash
# Debug steps
ssh root@10.166.14.36 << 'REMOTE'
# Check if aux device exists
ls /sys/bus/auxiliary/devices/ | grep -E "ice|cnic"

# Check fwctl core
lsmod | grep fwctl

# Check recent errors
dmesg | grep -i error | tail -20
REMOTE
```

### Issue: Password prompts (automation)

For automation without password prompts, set up SSH keys:

```bash
# Generate key if needed
ssh-keygen -t ed25519 -f ~/.ssh/id_tsdk_remote

# Copy to remote system
ssh-copy-id -i ~/.ssh/id_tsdk_remote root@10.166.14.36

# Use key in commands
ssh -i ~/.ssh/id_tsdk_remote root@10.166.14.36 "command"
```

## Quick Command Reference

```bash
# Full deployment sequence (copy and paste)
cd <driver_source_directory>

# 1. Create package
mkdir -p /tmp/ice-fwctl-deploy && cd /tmp/ice-fwctl-deploy
# [Copy files here as per Step 2.1]

# 2. Transfer
scp -r ./* root@10.166.14.36:/root/ice-driver-fwctl/

# 3. Build
ssh root@10.166.14.36 "cd /root/ice-driver-fwctl && bash build_and_load.sh"

# 4. Load
ssh root@10.166.14.36 "cd /root/ice-driver-fwctl && sudo bash load_modules.sh"

# 5. Verify
ssh root@10.166.14.36 "ls -la /dev/fwctl/fwctl0"

# 6. Copy UAPI to TSDK
TSDK_PATH="/mnt/c/Users/cagross/OneDrive - Intel Corporation/Documents/Code/libraries.network.ethernet.tools.sdk"
cp include/uapi/linux/fwctl_ieth.h "$TSDK_PATH/fwctl-poc/include/"
```

## Important Notes

### From Development Team Message

1. **Compile test only**: The driver is compile-tested but not fully validated on hardware
2. **No opcode validation**: Currently accepts any opcode - needs validation logic added
3. **Descriptor differences**:
   - ice: Uses `libie_aq_desc` (full Admin Queue descriptor)
   - ixd: Uses simple `u16 opcode` (may need enhancement)
4. **Buffer write-back**: Output is written back to input buffer (in-place)
5. **Guards needed**: Check for `#ifdef CONFIG_FWCTL_IETH` guards in code

### Security Note

The password "berta" is documented here for testing purposes. In production:
- Use SSH keys (see Troubleshooting section)
- Restrict network access to test system
- Rotate credentials regularly

## Success Criteria

✅ Deployment is successful when:
- [ ] All modules build without errors
- [ ] `ice.ko` loads successfully
- [ ] Auxiliary driver loads (if separate module)
- [ ] `/dev/fwctl/fwctl0` exists with correct permissions
- [ ] `FWCTL_INFO` ioctl returns device information
- [ ] `dmesg` shows no fwctl/ice errors
- [ ] UAPI header copied to TSDK repo

## Related Documentation

After deployment, see these TSDK documents:
- `fwctl-poc/INTEGRATION_GUIDE.md` - Architecture details
- `fwctl-poc/TSDK_INTEGRATION.md` - TSDK API integration
- `fwctl-poc/QUICK_CHECKLIST.md` - Full integration checklist
- `docs/remote_testing.md` - General remote system info
