# Intel Ethernet fwctl — Real Hardware PoC

## Overview

This directory contains the **Phase 2** real-hardware implementation of the
Intel Ethernet fwctl stack. Userspace issues AdminQ commands through
`/dev/fwctl/fwctl0` and the firmware on an E835-CC NIC executes them.

For the **Phase 1** software stub (no real hardware, platform device, four
hardcoded opcodes) see [`fwctl-stub/`](../../../fwctl-stub/README.md) at the
repo root.

## Full two-phase flow

```
Phase 1 — stub (fwctl-stub/)
──────────────────────────────────────────────────────────
userspace ──FWCTL_RPC──▶ fwctl core ──▶ fwctl_stub.ko
                                              │
                                    hardcoded fake responses

Phase 2 — real hardware (this directory)
──────────────────────────────────────────────────────────
userspace ──FWCTL_RPC──▶ fwctl core ──▶ ieth_fwctl
                                              │ validate opcode/len/scope
                                        ice_fwctl_shim
                                              │ kprobe → ice_aq_send_cmd
                                         PCIe AdminQ ──▶ E835 Firmware
```

### Phase 2 component detail

### Architecture

```
 userspace (test_fwctl_ieth)
       │ ioctl(FWCTL_RPC)
       ▼
 fwctl core (/dev/fwctl/fwctl0)
       │ .fw_rpc()
       ▼
 ieth_fwctl (auxiliary driver)
       │ validate → .send()
       ▼
 ice_fwctl_shim (auxiliary device)
       │ ice_aq_send_cmd(hw, desc, buf, len, NULL)
       ▼
 ice driver AdminQ → PCIe → E835 Firmware
```

## Hardware & Environment

| Item | Value |
|------|-------|
| NIC | Intel E835-CC QSFP (8086:1249) |
| BDF | 0000:45:00.0 |
| OS | Rocky Linux, kernel 6.12.0-211.7.1.el10\_2.x86\_64 |
| FW Version | 198.162.190 (API 1.163.40) |
| CPU Feature | IBT (Indirect Branch Tracking) enabled |
| Kernel Config | CONFIG\_X86\_KERNEL\_IBT=y |

## Components

### 1. ice\_fwctl\_shim (shim/ice\_fwctl\_shim.c)

Creates an `ice.fwctl` auxiliary device and provides the real AdminQ send
path. The stock 6.12 ice driver does not export `ice_aq_send_cmd` or create
a fwctl aux device — this shim bridges both gaps.

**Key techniques:**
- Resolves `ice_aq_send_cmd` address via kprobe symbol lookup
- Locates `struct ice_hw` within `struct ice_pf` at BTF-determined offset (5880 bytes)
- **On IBT kernels:** Restores sealed `endbr64` instruction via `vmap` writable alias
  (allows indirect call without triggering #CP fault)
- Validates hw pointer by checking `hw->hw_addr` non-NULL and `hw->back == pf`

**Module parameters:**
- `fwctl_bus` (uint) — PCI bus of ice device (default: 0x45)
- `fwctl_devfn` (uint) — PCI devfn (default: 0)
- `use_loopback` (bool) — Fall back to loopback mode (default: false)

### 2. ieth\_fwctl (ieth/main.c)

Standard fwctl auxiliary bus driver for Intel Ethernet. Binds to the
`ice.fwctl` aux device and exposes AdminQ to userspace.

**Validation (iethctl\_validate\_rpc):**
- Opcode range: 0x0001–0x0FFF (rejects out-of-range as EOPNOTSUPP)
- Descriptor: must be exactly 32 bytes or 0
- Payload: maximum 4096 bytes
- Pointer/length consistency
- Scope gating: requires FWCTL\_RPC\_CONFIGURATION or higher

### 3. Userspace test (userspace/test\_fwctl\_ieth.c)

Comprehensive E2E test suite:

| Test | What it proves |
|------|---------------|
| A: FWCTL\_INFO | Device type = IETH, caps = QUERY+SEND |
| B: Real AQ get\_ver | **Real firmware responds** with FW version |
| C: Validation (×5) | Bad opcode/desc/payload rejected correctly |
| D: FW error | Invalid AQ opcode 0xFFFF rejected by firmware |
| E: Stress | 4 threads × 50 iterations = 200 RPCs, no oops |

## IBT / CET Challenge & Solution

### Problem

On x86\_64 with `CONFIG_X86_KERNEL_IBT=y`, the CPU enforces Indirect Branch
Tracking. Every indirect call target must begin with `endbr64` (0xf3 0f 1e fa).

The kernel "seals" `endbr64` instructions of static functions to `NOP4` at
module load time (via `alternative_instructions` / `ibt_seal`). This means
`ice_aq_send_cmd` — a static function in the ice module — cannot be called
through a function pointer from an out-of-tree module.

Attempting to do so triggers a `#CP` (Control Protection) fault:
```
kernel BUG at arch/x86/kernel/cet.c:102!
RIP: 0010:ice_aq_send_cmd+0x4/0xf0 [ice]
```

### Failed approaches

1. **NOTRACK prefix** (`.byte 0x3e`) — `NO_TRACK_EN` not set in `MSR_IA32_S_CET`
2. **`__attribute__((nocf_check))`** — Generates call to `__x86_indirect_thunk_nt_rax` which is not exported to OOT modules

### Working solution: vmap-based endbr64 restoration

```c
static void *unseal_endbr64(void *kprobe_addr)
{
    void *func_entry = kprobe_addr - 4;
    struct page *page = vmalloc_to_page(func_entry);
    void *writable = vmap(&page, 1, VM_MAP, PAGE_KERNEL);

    memcpy(writable + offset_in_page(func_entry),
           (u8[]){0xf3, 0x0f, 0x1e, 0xfa}, 4);
    vunmap(writable);
    sync_core();
    return func_entry;
}
```

This creates a writable alias of the code page via `vmap`, writes the real
`endbr64` bytes back, then unmaps. The original page remains RO+X. After
this, the normal kernel retpoline thunk indirect call succeeds.

## Build & Deploy

```bash
# On target system:
cd /root/ice-driver-fwctl
make                      # builds shim + ieth modules
make check                # verifies .ko files exist and deps correct
make userspace            # builds test binary

# Load:
modprobe fwctl
insmod shim/ice_fwctl_shim.ko use_loopback=false
insmod ieth/ieth_fwctl.ko

# Test:
./userspace/test_fwctl_ieth
```

### Kconfig dependencies

**ice\_fwctl\_shim:**
- `PCI`, `FWCTL`, `ICE`, `KPROBES`, `AUXILIARY_BUS`

**ieth\_fwctl:**
- `FWCTL`, `AUXILIARY_BUS`

## Test Results

```
=== FWCTL Intel Ethernet (ieth) Comprehensive Test Suite ===
  PASS [info-type] device_type=5 (IETH)
  PASS [info-caps] uctx_caps=0x00000003 (QUERY+SEND)
  PASS [real-aq] FW responded: retval=0, FW ver=198.162.190 API=1.163.40
  PASS [bad-opcode] rejected with EOPNOTSUPP as expected
  PASS [bad-desc-len] rejected with EINVAL as expected
  PASS [big-payload] rejected with EINVAL as expected
  PASS [send-no-desc] rejected with EINVAL as expected
  PASS [scope-gate] rejected at low scope: Operation not permitted
  PASS [fw-error] FW rejected invalid opcode: Input/output error
  PASS [stress] 200 RPCs across 4 threads — no errors, no oops
Passed: 10  Failed: 0  Total: 10
*** ALL TESTS PASSED ***
```

**Performance:** 10,483.8 RPCs/sec sustained across 4 threads.

## File Layout

```
ice-driver-fwctl/
├── Makefile                    # Top-level build (shim + ieth + userspace)
├── load_modules.sh             # Module load script
├── include/
│   ├── compat.h                # Backport shims (kzalloc_obj, FWCTL_DEVICE_TYPE_IETH)
│   ├── linux/intel/libie/      # libie headers (dev.h, adminq.h, etc.)
│   └── uapi/fwctl/ieth.h      # UAPI: ieth fwctl command definitions
├── shim/
│   ├── Kconfig                 # ICE_FWCTL_SHIM config
│   ├── Makefile
│   └── ice_fwctl_shim.c       # Real AdminQ shim (vmap IBT fix)
├── ieth/
│   ├── Kconfig                 # FWCTL_IETH config
│   ├── Makefile
│   └── main.c                  # fwctl auxiliary driver
└── userspace/
    └── test_fwctl_ieth.c       # E2E test suite
```

## Production Path

In the upstream 7.1+ kernel, the ice driver itself creates the fwctl auxiliary
device via `ice_plug_fwctl()` and sets `idev->fwctl.send` directly to
`ice_ctlq_fwctl_req`. No shim, kprobe tricks, or endbr64 manipulation needed.

This PoC demonstrates the complete fwctl data path working correctly on real
hardware with the stock 6.12 enterprise kernel that lacks native fwctl support
in the ice driver.
