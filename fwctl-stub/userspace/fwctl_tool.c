/*
 * fwctl_tool.c - Userspace CLI for the fwctl stub POC
 *
 * Usage:
 *   fwctl_tool info
 *   fwctl_tool rpc <opcode_hex> [scope]
 *
 * scope values: configuration (default), debug_ro, debug_write, debug_write_full
 *
 * Examples:
 *   sudo ./fwctl_tool info
 *   sudo ./fwctl_tool rpc 0x0001
 *   sudo ./fwctl_tool rpc 0x0002 debug_ro
 *   sudo ./fwctl_tool rpc 0x0003
 *   sudo ./fwctl_tool rpc 0x0004
 *   sudo ./fwctl_tool rpc 0xFFFF          # unknown opcode -> EOPNOTSUPP
 */

#define _GNU_SOURCE   /* for strerror() in older glibc */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include "fwctl_tool.h"

/* ── Helpers ─────────────────────────────────────────────────────── */

static const char *scope_name(enum fwctl_rpc_scope scope)
{
	switch (scope) {
	case FWCTL_RPC_CONFIGURATION:    return "CONFIGURATION";
	case FWCTL_RPC_DEBUG_READ_ONLY:  return "DEBUG_READ_ONLY";
	case FWCTL_RPC_DEBUG_WRITE:      return "DEBUG_WRITE";
	case FWCTL_RPC_DEBUG_WRITE_FULL: return "DEBUG_WRITE_FULL";
	default:                         return "UNKNOWN";
	}
}

static enum fwctl_rpc_scope parse_scope(const char *s)
{
	if (!s || strcmp(s, "configuration") == 0)
		return FWCTL_RPC_CONFIGURATION;
	if (strcmp(s, "debug_ro") == 0)
		return FWCTL_RPC_DEBUG_READ_ONLY;
	if (strcmp(s, "debug_write") == 0)
		return FWCTL_RPC_DEBUG_WRITE;
	if (strcmp(s, "debug_write_full") == 0)
		return FWCTL_RPC_DEBUG_WRITE_FULL;

	fprintf(stderr, "Unknown scope '%s'; defaulting to CONFIGURATION.\n", s);
	return FWCTL_RPC_CONFIGURATION;
}

static int open_device(void)
{
	int fd = open(FWCTL_DEVICE_PATH, O_RDWR);

	if (fd < 0) {
		fprintf(stderr,
			"Error: cannot open %s: %s\n"
			"  Is the fwctl_stub module loaded?\n"
			"  Try: sudo modprobe fwctl && sudo insmod fwctl_stub.ko\n",
			FWCTL_DEVICE_PATH, strerror(errno));
	}
	return fd;
}

/* ── 'info' sub-command ──────────────────────────────────────────── */

static int cmd_info(void)
{
	struct stub_fwctl_info dev_data;
	struct fwctl_info info;
	int fd;
	int ret = 0;

	memset(&dev_data, 0, sizeof(dev_data));
	memset(&info, 0, sizeof(info));

	info.size           = sizeof(info);
	info.flags          = 0;
	info.device_data_len = sizeof(dev_data);
	info.out_device_data = (uint64_t)(uintptr_t)&dev_data;

	fd = open_device();
	if (fd < 0)
		return 1;

	if (ioctl(fd, FWCTL_INFO, &info) < 0) {
		fprintf(stderr, "FWCTL_INFO failed: %s (errno=%d)\n",
			strerror(errno), errno);
		ret = 1;
		goto out;
	}

	printf("Device type   : 0x%04x%s\n",
	       info.out_device_type,
	       (info.out_device_type == FWCTL_DEVICE_TYPE_STUB) ?
	       " (STUB)" : "");
	printf("Capabilities  : 0x%08x\n", dev_data.capabilities);
	printf("Num opcodes   : %u\n",     dev_data.num_opcodes);

out:
	close(fd);
	return ret;
}

/* ── 'rpc' sub-command ───────────────────────────────────────────── */

/*
 * Print a GET_VERSION response.
 */
static void print_version_resp(const struct stub_version_resp *r)
{
	printf("  major     : %u\n",   r->major);
	printf("  minor     : %u\n",   r->minor);
	printf("  patch     : %u\n",   r->patch);
	printf("  build_id  : %.*s\n", (int)sizeof(r->build_id), r->build_id);
}

/*
 * Print a GET_DEVICE_INFO response.
 */
static void print_device_info_resp(const struct stub_device_info_resp *r)
{
	printf("  device_id   : 0x%04x\n",           r->device_id);
	printf("  vendor_id   : 0x%04x%s\n",          r->vendor_id,
	       (r->vendor_id == 0x8086) ? " (Intel)" : "");
	printf("  subsystem   : 0x%04x / 0x%04x\n",   r->subsystem_vendor_id,
	       r->subsystem_id);
	printf("  mac_addr    : %02x:%02x:%02x:%02x:%02x:%02x\n",
	       r->mac_addr[0], r->mac_addr[1], r->mac_addr[2],
	       r->mac_addr[3], r->mac_addr[4], r->mac_addr[5]);
	printf("  num_pfs     : %u\n", r->num_pfs);
	printf("  num_vfs     : %u\n", r->num_vfs);
	printf("  board_name  : %.*s\n",
	       (int)sizeof(r->board_name), r->board_name);
}

/*
 * Print a GET_NVM_INFO response.
 */
static void print_nvm_info_resp(const struct stub_nvm_info_resp *r)
{
	printf("  nvm_size         : %u bytes (%u MB)\n",
	       r->nvm_size, r->nvm_size / (1024 * 1024));
	printf("  nvm_version      : 0x%06x (%u.%u.%u)\n",
	       r->nvm_version,
	       (r->nvm_version >> 16) & 0xFF,
	       (r->nvm_version >>  8) & 0xFF,
	       (r->nvm_version)       & 0xFF);
	printf("  nvm_valid        : %u\n", r->nvm_valid);
	printf("  rollback_allowed : %u\n", r->rollback_allowed);
}

static int cmd_rpc(uint16_t opcode, enum fwctl_rpc_scope scope)
{
	/*
	 * Build a request large enough for the biggest possible request type
	 * (currently stub_led_blink_req).  Zero-initialise, then fill the
	 * common header.
	 */
	union {
		struct stub_rpc_hdr     hdr;
		struct stub_led_blink_req led;
	} req;

	/*
	 * Response buffer — sized to the largest possible response.
	 */
	union {
		struct stub_version_resp     ver;
		struct stub_device_info_resp dev;
		struct stub_nvm_info_resp    nvm;
		struct stub_led_blink_resp   led;
		uint8_t raw[256];
	} resp;

	struct fwctl_rpc rpc;
	int fd;
	int ret = 0;

	memset(&req,  0, sizeof(req));
	memset(&resp, 0, sizeof(resp));

	req.hdr.opcode = opcode;
	req.hdr.flags  = 0;

	/* SET_LED_BLINK: fill stub request fields */
	if (opcode == STUB_OP_SET_LED_BLINK) {
		req.led.port         = 0;
		req.led.duration_sec = 5;
	}

	memset(&rpc, 0, sizeof(rpc));
	rpc.size    = sizeof(rpc);
	rpc.scope   = (uint32_t)scope;
	rpc.in_len  = sizeof(req);
	rpc.out_len = sizeof(resp);
	rpc.in      = (uint64_t)(uintptr_t)&req;
	rpc.out     = (uint64_t)(uintptr_t)&resp;

	fd = open_device();
	if (fd < 0)
		return 1;

	printf("Opcode      : 0x%04x\n", opcode);
	printf("Scope       : %s\n", scope_name(scope));

	if (ioctl(fd, FWCTL_RPC, &rpc) < 0) {
		if (errno == EOPNOTSUPP) {
			printf("Status      : EOPNOTSUPP (opcode not supported by stub)\n");
		} else if (errno == EPERM) {
			printf("Status      : EPERM (CAP_SYS_RAWIO required for this scope)\n");
		} else {
			fprintf(stderr, "FWCTL_RPC failed: %s (errno=%d)\n",
				strerror(errno), errno);
			ret = 1;
		}
		goto out;
	}

	printf("Status      : OK\n");
	printf("Response    :\n");

	switch (opcode) {
	case STUB_OP_GET_VERSION:
		print_version_resp(&resp.ver);
		break;
	case STUB_OP_GET_DEVICE_INFO:
		print_device_info_resp(&resp.dev);
		break;
	case STUB_OP_GET_NVM_INFO:
		print_nvm_info_resp(&resp.nvm);
		break;
	case STUB_OP_SET_LED_BLINK:
		printf("  led_status : %u (0 = success)\n", resp.led.status);
		break;
	default:
		printf("  (raw %u bytes)\n", rpc.out_len);
		break;
	}

out:
	close(fd);
	return ret;
}

/* ── main ────────────────────────────────────────────────────────── */

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage:\n"
		"  %s info\n"
		"  %s rpc <opcode_hex> [scope]\n"
		"\n"
		"scope: configuration (default) | debug_ro | debug_write | debug_write_full\n"
		"\n"
		"Opcodes:\n"
		"  0x0001  GET_VERSION\n"
		"  0x0002  GET_DEVICE_INFO\n"
		"  0x0003  GET_NVM_INFO\n"
		"  0x0004  SET_LED_BLINK\n"
		"\n"
		"Examples:\n"
		"  sudo %s info\n"
		"  sudo %s rpc 0x0001\n"
		"  sudo %s rpc 0x0002 debug_ro\n"
		"  sudo %s rpc 0x0004\n",
		prog, prog, prog, prog, prog, prog);
}

int main(int argc, char *argv[])
{
	if (argc < 2) {
		usage(argv[0]);
		return 1;
	}

	if (strcmp(argv[1], "info") == 0) {
		return cmd_info();
	}

	if (strcmp(argv[1], "rpc") == 0) {
		unsigned long opcode_ul;
		uint16_t opcode;
		enum fwctl_rpc_scope scope;
		char *endptr;

		if (argc < 3) {
			fprintf(stderr, "Error: 'rpc' requires an opcode argument.\n\n");
			usage(argv[0]);
			return 1;
		}

		errno = 0;
		opcode_ul = strtoul(argv[2], &endptr, 0);
		if (errno != 0 || *endptr != '\0' || opcode_ul > UINT16_MAX) {
			fprintf(stderr, "Error: invalid opcode '%s'.\n", argv[2]);
			return 1;
		}
		opcode = (uint16_t)opcode_ul;

		scope = parse_scope(argc >= 4 ? argv[3] : NULL);

		return cmd_rpc(opcode, scope);
	}

	fprintf(stderr, "Error: unknown command '%s'.\n\n", argv[1]);
	usage(argv[0]);
	return 1;
}
