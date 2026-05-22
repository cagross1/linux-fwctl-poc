/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * fwctl_stub_uapi.h - Shared opcode and struct definitions
 *
 * This header is shared between the fwctl_stub kernel module and the
 * fwctl_tool userspace utility. All types use __u8/__u16/__u32/__u64 so
 * it compiles correctly in both kernel and userspace contexts.
 *
 * Kernel:    include this directly — linux/types.h provides __u8 etc.
 * Userspace: include this directly — stdint.h fallback is used when
 *            kernel headers are not installed.
 */

#ifndef _FWCTL_STUB_UAPI_H
#define _FWCTL_STUB_UAPI_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
/* Userspace: pull in standard integer types if not already available
 * from a prior <linux/types.h> inclusion (detected via __BIT_TYPES_DEFINED__).
 */
#include <stdint.h>
#ifndef __u8_defined
#define __u8_defined
typedef uint8_t  __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef uint64_t __u64;
#endif
#endif /* __KERNEL__ */

/* ── Opcodes ────────────────────────────────────────────────────── */
#define STUB_OP_GET_VERSION       0x0001
#define STUB_OP_GET_DEVICE_INFO   0x0002
#define STUB_OP_GET_NVM_INFO      0x0003
#define STUB_OP_SET_LED_BLINK     0x0004

/* ── Generic request header (first field of every RPC in-buffer) ─── */
struct stub_rpc_hdr {
	__u16 opcode;
	__u16 flags;
	__u32 reserved;
};

/* ── GET_VERSION (0x0001) ────────────────────────────────────────── */
/* Request:  stub_rpc_hdr only (no extra payload)                     */
struct stub_version_resp {
	__u16 opcode;
	__u16 status;		/* 0 = success */
	__u8  major;
	__u8  minor;
	__u16 patch;
	char  build_id[32];	/* e.g., "fwctl-stub-poc-v1" */
};

/* ── GET_DEVICE_INFO (0x0002) ────────────────────────────────────── */
struct stub_device_info_resp {
	__u16 opcode;
	__u16 status;
	__u16 device_id;		/* 0xDEAD */
	__u16 vendor_id;		/* 0x8086 (Intel) */
	__u16 subsystem_id;
	__u16 subsystem_vendor_id;
	__u8  mac_addr[6];		/* fake MAC */
	__u8  num_pfs;
	__u8  num_vfs;
	char  board_name[32];	/* e.g., "CNIC Scenic Stub" */
};

/* ── GET_NVM_INFO (0x0003) ───────────────────────────────────────── */
struct stub_nvm_info_resp {
	__u16 opcode;
	__u16 status;
	__u32 nvm_size;		/* bytes */
	__u32 nvm_version;	/* packed major.minor.build */
	__u8  nvm_valid;	/* 1 = valid */
	__u8  rollback_allowed;	/* 1 = yes */
	__u16 reserved;
};

/* ── SET_LED_BLINK (0x0004) ──────────────────────────────────────── */
struct stub_led_blink_req {
	struct stub_rpc_hdr hdr;
	__u8  port;		/* which port */
	__u8  duration_sec;	/* blink duration in seconds */
	__u16 reserved;
};

struct stub_led_blink_resp {
	__u16 opcode;
	__u16 status;		/* 0 = success */
};

/* ── FWCTL_INFO device-specific data ─────────────────────────────── */
struct stub_fwctl_info {
	__u32 capabilities;	/* bitmask: bit N = opcode (N+1) supported */
	__u16 num_opcodes;	/* number of supported RPC opcodes */
	__u16 reserved;
};

#endif /* _FWCTL_STUB_UAPI_H */
