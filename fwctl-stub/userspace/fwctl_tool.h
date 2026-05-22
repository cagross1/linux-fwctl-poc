/*
 * fwctl_tool.h - Userspace fwctl tool header
 *
 * Self-contained: defines the fwctl core uapi types inline so that
 * installing kernel headers is not required to build the tool.
 * The fwctl_stub_uapi.h shared header is included for stub-specific types.
 */

#ifndef _FWCTL_TOOL_H
#define _FWCTL_TOOL_H

#include <stdint.h>
#include <sys/ioctl.h>

/* Pull in stub opcodes and response structs (defines __u8/__u16/__u32/__u64
 * via stdint.h when not in kernel context).
 */
#include "../include/fwctl_stub_uapi.h"

/*
 * __aligned_u64 — matches the kernel uapi definition.
 * uint64_t is used; the 8-byte alignment attribute is kept for ABI
 * correctness even though the compiler would align it naturally.
 */
#ifndef __aligned_u64
#define __aligned_u64  uint64_t __attribute__((aligned(8)))
#endif

/* ── fwctl scope enum ────────────────────────────────────────────── */
enum fwctl_rpc_scope {
	FWCTL_RPC_CONFIGURATION    = 0,	/* no taint, no CAP needed   */
	FWCTL_RPC_DEBUG_READ_ONLY  = 1,	/* no taint                  */
	FWCTL_RPC_DEBUG_WRITE      = 2,	/* taints kernel             */
	FWCTL_RPC_DEBUG_WRITE_FULL = 3,	/* taints + CAP_SYS_RAWIO    */
};

/* ── fwctl core uapi structs ─────────────────────────────────────── */

/*
 * struct fwctl_info - payload for FWCTL_INFO ioctl
 *
 * Userspace sets size, flags, device_data_len, and out_device_data.
 * Kernel fills out_device_type and writes device-specific data to the
 * buffer pointed to by out_device_data.
 */
struct fwctl_info {
	__u32 size;
	__u32 flags;
	__u32 out_device_type;
	__u32 device_data_len;
	__aligned_u64 out_device_data;
};

/*
 * struct fwctl_rpc - payload for FWCTL_RPC ioctl
 *
 * Userspace sets size, scope, in_len, out_len, in (ptr to request buffer),
 * and out (ptr to response buffer).  Kernel writes up to out_len bytes of
 * response data to *out.
 */
struct fwctl_rpc {
	__u32 size;
	__u32 scope;		/* enum fwctl_rpc_scope */
	__u32 in_len;
	__u32 out_len;
	__aligned_u64 in;
	__aligned_u64 out;
};

/* ── ioctl numbers ───────────────────────────────────────────────── */
/*
 * The real fwctl kernel uapi uses FWCTL_TYPE = 0x9A with plain _IO (not
 * _IOWR) because extensibility is handled via the 'size' field inside each
 * struct, not via the ioctl number.  Verified against:
 *   /lib/modules/6.12.0-211.7.1.el10_2.x86_64/build/include/uapi/fwctl/fwctl.h
 */
#define FWCTL_TYPE  0x9A
#define FWCTL_INFO  _IO(FWCTL_TYPE, 0)
#define FWCTL_RPC   _IO(FWCTL_TYPE, 1)

/* ── Device path ─────────────────────────────────────────────────── */
#define FWCTL_DEVICE_PATH  "/dev/fwctl/fwctl0"

/* ── Stub device type value ──────────────────────────────────────── */
#define FWCTL_DEVICE_TYPE_STUB  0x100

#endif /* _FWCTL_TOOL_H */
