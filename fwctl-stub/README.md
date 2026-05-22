# fwctl-stub — Software Stub for fwctl Subsystem

Stub kernel module that exercises the Linux `fwctl` subsystem without real
hardware. Used as the initial bootstrapping phase before real NIC firmware
execution was implemented.

## What it does

`fwctl_stub.ko` registers a fake fwctl device via a `platform_device` (no
real hardware). It handles four hardcoded RPC opcodes and returns simulated
responses, letting userspace and the fwctl core be validated end-to-end before
a real AdminQ backend existed.

```
userspace  ──ioctl(FWCTL_RPC)──▶  /dev/fwctl/fwctl0
                                        │
                                  fwctl core (in-tree)
                                        │ .fw_rpc()
                                  fwctl_stub.ko  ← this directory
                                        │
                               hardcoded stub responses
                               (no real hardware)
```

## Files

| File | Description |
|------|-------------|
| `kernel/fwctl_stub.c` | Stub driver: `platform_device` + four RPC opcodes |
| `kernel/fwctl_stub.h` | Internal structs used by the stub |
| `kernel/Makefile` | OOT build against the running kernel |
| `include/fwctl_stub_uapi.h` | Opcode constants and request/response structs |
| `userspace/fwctl_tool.c` | Interactive CLI: `info` and `rpc <opcode> [scope]` |
| `userspace/fwctl_tool.h` | Self-contained fwctl UAPI types for the CLI |
| `userspace/Makefile` | Builds `fwctl_tool` |

## Build and load

```bash
# Kernel module
cd fwctl-stub/kernel
make
sudo modprobe fwctl
sudo insmod fwctl_stub.ko
ls /dev/fwctl/          # fwctl0 should appear

# Userspace CLI
cd fwctl-stub/userspace
make
```

## Usage

```bash
# Device info
sudo ./fwctl_tool info

# Send RPC by opcode (configuration scope by default)
sudo ./fwctl_tool rpc 0x0001              # GET_VERSION
sudo ./fwctl_tool rpc 0x0002 debug_ro    # GET_DEVICE_INFO
sudo ./fwctl_tool rpc 0x0003             # GET_NVM_INFO
sudo ./fwctl_tool rpc 0x0004             # SET_LED_BLINK
sudo ./fwctl_tool rpc 0xFFFF             # unknown → EOPNOTSUPP
```

## Supported opcodes

| Opcode | Name | Notes |
|--------|------|-------|
| `0x0001` | `GET_VERSION` | Returns stub version string |
| `0x0002` | `GET_DEVICE_INFO` | Returns fake device info |
| `0x0003` | `GET_NVM_INFO` | Returns fake NVM info |
| `0x0004` | `SET_LED_BLINK` | Accepts blink request, confirms |
| other | — | Returns `EOPNOTSUPP` |

All struct definitions are in `include/fwctl_stub_uapi.h`.

---

## Full fwctl flow — stub to real hardware

This stub was phase 1. Phase 2 replaced it with real AdminQ firmware execution
on an Intel E835-CC NIC. The complete two-phase flow is documented in
[`drivers/fwctl/poc/README.md`](../drivers/fwctl/poc/README.md).

```
Phase 1 — stub (this directory)
─────────────────────────────────────────────────────
userspace ──FWCTL_RPC──▶ fwctl core ──▶ fwctl_stub.ko
                                              │
                                    hardcoded fake responses

Phase 2 — real hardware (drivers/fwctl/)
─────────────────────────────────────────────────────
userspace ──FWCTL_RPC──▶ fwctl core ──▶ ieth_fwctl (drivers/fwctl/ieth/)
                                              │ validate opcode/len/scope
                                        ice_fwctl_shim (drivers/fwctl/poc/)
                                              │ kprobe → ice_aq_send_cmd
                                         PCIe AdminQ ──▶ E835 Firmware
```

The userspace FWCTL_RPC ioctl and the fwctl core are identical in both phases;
only the backend driver changes. The real driver stack lives at:

- `drivers/fwctl/ieth/main.c` — fwctl auxiliary driver for Intel Ethernet
- `drivers/fwctl/poc/ice_fwctl_shim.c` — shim that bridges 6.12 ice driver to fwctl
- `tools/testing/selftests/fwctl/test_fwctl_ieth.c` — E2E test suite
