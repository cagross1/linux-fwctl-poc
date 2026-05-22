#!/usr/bin/env python3
"""
fwctl_tool.py - Python companion to fwctl_tool for quick experimentation.

Usage:
    sudo python3 fwctl_tool.py info
    sudo python3 fwctl_tool.py rpc 0x0001
    sudo python3 fwctl_tool.py rpc 0x0002 debug_ro
    sudo python3 fwctl_tool.py rpc 0x0003
    sudo python3 fwctl_tool.py rpc 0x0004
    sudo python3 fwctl_tool.py rpc 0xFFFF        # -> EOPNOTSUPP

References:
    - Broadcom fwctl_client.py: https://github.com/Broadcom/fwctl-tools/blob/master/fwctl_client.py
    - Linux fwctl uapi: include/uapi/fwctl/fwctl.h
"""

import argparse
import ctypes
import errno
import fcntl
import os
import struct
import sys

# ── Device path ────────────────────────────────────────────────────
FWCTL_DEVICE_PATH = "/dev/fwctl/fwctl0"

# ── ioctl numbers ──────────────────────────────────────────────────
# Real fwctl uapi (Linux >= 6.12) uses plain _IO (not _IOWR) because
# extensibility is handled by the 'size' field inside each struct.
# FWCTL_TYPE = 0x9A, verified against uapi/fwctl/fwctl.h.
def _io(t, nr):
    return ((t & 0xFF) << 8) | (nr & 0xFF)

FWCTL_TYPE = 0x9A
FWCTL_INFO = _io(FWCTL_TYPE, 0)   # 0x9A00
FWCTL_RPC  = _io(FWCTL_TYPE, 1)   # 0x9A01

# ── Scope ──────────────────────────────────────────────────────────
SCOPES = {
    "configuration":      0,
    "debug_ro":           1,
    "debug_write":        2,
    "debug_write_full":   3,
}
SCOPE_NAMES = {v: k for k, v in SCOPES.items()}

# ── Opcodes ────────────────────────────────────────────────────────
STUB_OP_GET_VERSION     = 0x0001
STUB_OP_GET_DEVICE_INFO = 0x0002
STUB_OP_GET_NVM_INFO    = 0x0003
STUB_OP_SET_LED_BLINK   = 0x0004

OPCODE_NAMES = {
    STUB_OP_GET_VERSION:     "GET_VERSION",
    STUB_OP_GET_DEVICE_INFO: "GET_DEVICE_INFO",
    STUB_OP_GET_NVM_INFO:    "GET_NVM_INFO",
    STUB_OP_SET_LED_BLINK:   "SET_LED_BLINK",
}

FWCTL_DEVICE_TYPE_STUB = 0x100

# ── ctypes structs ─────────────────────────────────────────────────
class FwctlInfo(ctypes.Structure):
    """Maps to struct fwctl_info in include/uapi/fwctl/fwctl.h"""
    _pack_ = 8
    _fields_ = [
        ("size",            ctypes.c_uint32),
        ("flags",           ctypes.c_uint32),
        ("out_device_type", ctypes.c_uint32),
        ("device_data_len", ctypes.c_uint32),
        ("out_device_data", ctypes.c_uint64),
    ]

class FwctlRpc(ctypes.Structure):
    """Maps to struct fwctl_rpc in include/uapi/fwctl/fwctl.h"""
    _pack_ = 8
    _fields_ = [
        ("size",    ctypes.c_uint32),
        ("scope",   ctypes.c_uint32),
        ("in_len",  ctypes.c_uint32),
        ("out_len", ctypes.c_uint32),
        ("in_ptr",  ctypes.c_uint64),
        ("out_ptr", ctypes.c_uint64),
    ]

class StubFwctlInfo(ctypes.Structure):
    _pack_ = 4
    _fields_ = [
        ("capabilities", ctypes.c_uint32),
        ("num_opcodes",  ctypes.c_uint16),
        ("reserved",     ctypes.c_uint16),
    ]

class StubRpcHdr(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("opcode",   ctypes.c_uint16),
        ("flags",    ctypes.c_uint16),
        ("reserved", ctypes.c_uint32),
    ]

class StubLedBlinkReq(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("hdr",          StubRpcHdr),
        ("port",         ctypes.c_uint8),
        ("duration_sec", ctypes.c_uint8),
        ("reserved",     ctypes.c_uint16),
    ]

class StubVersionResp(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("opcode",   ctypes.c_uint16),
        ("status",   ctypes.c_uint16),
        ("major",    ctypes.c_uint8),
        ("minor",    ctypes.c_uint8),
        ("patch",    ctypes.c_uint16),
        ("build_id", ctypes.c_char * 32),
    ]

class StubDeviceInfoResp(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("opcode",              ctypes.c_uint16),
        ("status",              ctypes.c_uint16),
        ("device_id",           ctypes.c_uint16),
        ("vendor_id",           ctypes.c_uint16),
        ("subsystem_id",        ctypes.c_uint16),
        ("subsystem_vendor_id", ctypes.c_uint16),
        ("mac_addr",            ctypes.c_uint8 * 6),
        ("num_pfs",             ctypes.c_uint8),
        ("num_vfs",             ctypes.c_uint8),
        ("board_name",          ctypes.c_char * 32),
    ]

class StubNvmInfoResp(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("opcode",           ctypes.c_uint16),
        ("status",           ctypes.c_uint16),
        ("nvm_size",         ctypes.c_uint32),
        ("nvm_version",      ctypes.c_uint32),
        ("nvm_valid",        ctypes.c_uint8),
        ("rollback_allowed", ctypes.c_uint8),
        ("reserved",         ctypes.c_uint16),
    ]

class StubLedBlinkResp(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("opcode", ctypes.c_uint16),
        ("status", ctypes.c_uint16),
    ]

# ── ioctl wrappers ─────────────────────────────────────────────────
def do_ioctl(fd, request, arg_bytes: bytearray) -> bytearray:
    """Issue an ioctl, returning the (potentially modified) buffer."""
    buf = (ctypes.c_char * len(arg_bytes)).from_buffer(arg_bytes)
    ret = fcntl.ioctl(fd, request, buf, True)
    return bytearray(buf)

# ── Commands ───────────────────────────────────────────────────────
def cmd_info():
    dev_buf = bytearray(ctypes.sizeof(StubFwctlInfo))

    info = FwctlInfo()
    info.size            = ctypes.sizeof(FwctlInfo)
    info.flags           = 0
    info.device_data_len = len(dev_buf)
    info.out_device_data = ctypes.addressof(
        (ctypes.c_char * len(dev_buf)).from_buffer(dev_buf))

    fd = os.open(FWCTL_DEVICE_PATH, os.O_RDWR)
    try:
        arg = bytearray(info)
        try:
            result_bytes = do_ioctl(fd, FWCTL_INFO, arg)
        except OSError as e:
            print(f"FWCTL_INFO failed: {e}")
            sys.exit(1)
    finally:
        os.close(fd)

    result = FwctlInfo.from_buffer_copy(result_bytes)
    dev_data = StubFwctlInfo.from_buffer_copy(dev_buf)

    dtype = result.out_device_type
    label = " (STUB)" if dtype == FWCTL_DEVICE_TYPE_STUB else ""
    print(f"Device type   : 0x{dtype:04x}{label}")
    print(f"Capabilities  : 0x{dev_data.capabilities:08x}")
    print(f"Num opcodes   : {dev_data.num_opcodes}")


def cmd_rpc(opcode: int, scope: int):
    # Build request
    if opcode == STUB_OP_SET_LED_BLINK:
        req = StubLedBlinkReq()
        req.hdr.opcode   = opcode
        req.port         = 0
        req.duration_sec = 5
    else:
        req = StubRpcHdr()
        req.opcode = opcode

    resp_buf = bytearray(256)

    rpc = FwctlRpc()
    rpc.size    = ctypes.sizeof(FwctlRpc)
    rpc.scope   = scope
    rpc.in_len  = ctypes.sizeof(req)
    rpc.out_len = len(resp_buf)
    rpc.in_ptr  = ctypes.addressof(req)
    rpc.out_ptr = ctypes.addressof(
        (ctypes.c_char * len(resp_buf)).from_buffer(resp_buf))

    scope_label = SCOPE_NAMES.get(scope, str(scope)).upper()
    opcode_label = OPCODE_NAMES.get(opcode, f"0x{opcode:04x}")
    print(f"Opcode      : 0x{opcode:04x} ({opcode_label})")
    print(f"Scope       : {scope_label}")

    fd = os.open(FWCTL_DEVICE_PATH, os.O_RDWR)
    try:
        arg = bytearray(rpc)
        try:
            do_ioctl(fd, FWCTL_RPC, arg)
        except OSError as e:
            if e.errno == errno.EOPNOTSUPP:
                print("Status      : EOPNOTSUPP (opcode not supported)")
                return
            elif e.errno == errno.EPERM:
                print("Status      : EPERM (CAP_SYS_RAWIO required)")
                return
            else:
                print(f"Status      : ERROR {e}")
                sys.exit(1)
    finally:
        os.close(fd)

    print("Status      : OK")
    print("Response    :")

    if opcode == STUB_OP_GET_VERSION:
        r = StubVersionResp.from_buffer_copy(resp_buf)
        print(f"  major     : {r.major}")
        print(f"  minor     : {r.minor}")
        print(f"  patch     : {r.patch}")
        print(f"  build_id  : {r.build_id.decode(errors='replace')}")
    elif opcode == STUB_OP_GET_DEVICE_INFO:
        r = StubDeviceInfoResp.from_buffer_copy(resp_buf)
        vendor_label = " (Intel)" if r.vendor_id == 0x8086 else ""
        mac = ":".join(f"{b:02x}" for b in r.mac_addr)
        print(f"  device_id   : 0x{r.device_id:04x}")
        print(f"  vendor_id   : 0x{r.vendor_id:04x}{vendor_label}")
        print(f"  subsystem   : 0x{r.subsystem_vendor_id:04x} / 0x{r.subsystem_id:04x}")
        print(f"  mac_addr    : {mac}")
        print(f"  num_pfs     : {r.num_pfs}")
        print(f"  num_vfs     : {r.num_vfs}")
        print(f"  board_name  : {r.board_name.decode(errors='replace')}")
    elif opcode == STUB_OP_GET_NVM_INFO:
        r = StubNvmInfoResp.from_buffer_copy(resp_buf)
        v = r.nvm_version
        print(f"  nvm_size         : {r.nvm_size} bytes ({r.nvm_size // (1024*1024)} MB)")
        print(f"  nvm_version      : 0x{v:06x} ({(v>>16)&0xFF}.{(v>>8)&0xFF}.{v&0xFF})")
        print(f"  nvm_valid        : {r.nvm_valid}")
        print(f"  rollback_allowed : {r.rollback_allowed}")
    elif opcode == STUB_OP_SET_LED_BLINK:
        r = StubLedBlinkResp.from_buffer_copy(resp_buf)
        print(f"  led_status : {r.status} (0 = success)")
    else:
        print(f"  (raw bytes: {resp_buf[:16].hex()}...)")


# ── Entry point ────────────────────────────────────────────────────
def main():
    parser = argparse.ArgumentParser(
        description="fwctl_tool.py — Python companion for the fwctl stub POC")
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("info", help="Query FWCTL_INFO")

    rpc_p = sub.add_parser("rpc", help="Send an RPC command")
    rpc_p.add_argument("opcode", help="Opcode in hex (e.g. 0x0001)")
    rpc_p.add_argument("scope", nargs="?", default="configuration",
                       choices=list(SCOPES.keys()),
                       help="RPC scope (default: configuration)")

    args = parser.parse_args()

    if args.command == "info":
        cmd_info()
    elif args.command == "rpc":
        opcode = int(args.opcode, 0)
        scope  = SCOPES[args.scope]
        cmd_rpc(opcode, scope)


if __name__ == "__main__":
    main()
