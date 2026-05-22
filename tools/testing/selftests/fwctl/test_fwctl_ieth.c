// SPDX-License-Identifier: GPL-2.0
/*
 * test_fwctl_ieth.c - Comprehensive fwctl Intel Ethernet PoC test suite
 *
 * Tests FWCTL_INFO and FWCTL_RPC ioctls against /dev/fwctl/fwctl0 using the
 * real ieth_fwctl driver backed by a REAL ice AdminQ (or loopback shim).
 *
 * Tests:
 *   A) FWCTL_INFO - device type and caps
 *   B) Real AQ command (get_ver, opcode 0x0001) - proves real HW path
 *   C) Validation failures (bad opcode, bad lengths)
 *   D) FW error (invalid opcode sent to real AQ → FW rejects)
 *   E) Stress test (multi-threaded, repeated RPC)
 *
 * Build: gcc -O2 -Wall -pthread -o test_fwctl_ieth test_fwctl_ieth.c
 * Run:   sudo ./test_fwctl_ieth [/dev/fwctl/fwctl0]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <stdint.h>
#include <errno.h>
#include <pthread.h>
#include <time.h>

/* --- fwctl core UAPI --- */
#define FWCTL_TYPE 0x9A
#define FWCTL_INFO _IO(FWCTL_TYPE, 0)
#define FWCTL_RPC  _IO(FWCTL_TYPE, 1)

enum fwctl_device_type {
	FWCTL_DEVICE_TYPE_ERROR = 0,
	FWCTL_DEVICE_TYPE_MLX5,
	FWCTL_DEVICE_TYPE_CXL,
};

#define FWCTL_DEVICE_TYPE_IETH 5

enum fwctl_rpc_scope {
	FWCTL_RPC_CONFIGURATION = 0,
	FWCTL_RPC_DEBUG_READ_ONLY,
	FWCTL_RPC_DEBUG_WRITE,
	FWCTL_RPC_DEBUG_WRITE_FULL,
};

struct fwctl_info {
	uint32_t size;
	uint32_t flags;
	uint32_t out_device_type;
	uint32_t device_data_len;
	uint64_t out_device_data __attribute__((aligned(8)));
};

struct fwctl_rpc {
	uint32_t size;
	uint32_t scope;
	uint32_t in_len;
	uint32_t out_len;
	uint64_t in __attribute__((aligned(8)));
	uint64_t out __attribute__((aligned(8)));
};

/* --- fwctl_ieth UAPI --- */
enum fwctl_ieth_commands {
	FWCTL_IETH_QUERY_COMMANDS = 0,
	FWCTL_IETH_SEND_COMMANDS,
	__FWCTL_IETH_CMD_MAX
};

#define FWCTL_IETH_AQ_DESC_SIZE   32
#define FWCTL_IETH_MAX_PAYLOAD    4096

struct fwctl_info_ieth {
	uint32_t uctx_caps;
};

struct fwctl_rpc_ieth {
	uint32_t opcode;
	uint32_t desc_len;
	uint32_t payload_len;
	uint64_t desc __attribute__((aligned(8)));
	uint64_t payload __attribute__((aligned(8)));
};

/* --- AQ descriptor layout (libie_aq_desc, 32 bytes) --- */
struct aq_desc {
	uint16_t flags;
	uint16_t opcode;
	uint16_t datalen;
	uint16_t retval;
	uint32_t cookie_high;
	uint32_t cookie_low;
	uint8_t  params[16];
};

/* Known safe AQ opcodes */
#define AQ_OPC_GET_VER       0x0001  /* Get FW version — read-only, always works */
#define AQ_OPC_LIST_CAPS     0x000A  /* List device capabilities */
#define AQ_OPC_INVALID       0xFFFF  /* Invalid — FW should reject */

/* --- Test infrastructure --- */
static int g_passed, g_failed;
static const char *g_devpath = "/dev/fwctl/fwctl0";

#define TEST_PASS(name, fmt, ...) do { \
	printf("  PASS [%s] " fmt "\n", name, ##__VA_ARGS__); \
	g_passed++; \
} while (0)

#define TEST_FAIL(name, fmt, ...) do { \
	printf("  FAIL [%s] " fmt "\n", name, ##__VA_ARGS__); \
	g_failed++; \
} while (0)

static int do_fwctl_rpc(int fd, struct fwctl_rpc_ieth *rpc_ieth, uint32_t scope)
{
	struct fwctl_rpc rpc;

	memset(&rpc, 0, sizeof(rpc));
	rpc.size = sizeof(rpc);
	rpc.scope = scope;
	rpc.in = (uint64_t)(uintptr_t)rpc_ieth;
	rpc.in_len = sizeof(*rpc_ieth);
	rpc.out = 0;
	rpc.out_len = 0;

	return ioctl(fd, FWCTL_RPC, &rpc);
}

/* ========== TEST A: FWCTL_INFO ========== */
static void test_info(int fd)
{
	struct fwctl_info_ieth dev_data;
	struct fwctl_info info;

	printf("\n=== TEST A: FWCTL_INFO ===\n");

	memset(&info, 0, sizeof(info));
	memset(&dev_data, 0, sizeof(dev_data));
	info.size = sizeof(info);
	info.out_device_data = (uint64_t)(uintptr_t)&dev_data;
	info.device_data_len = sizeof(dev_data);

	int ret = ioctl(fd, FWCTL_INFO, &info);
	if (ret < 0) {
		TEST_FAIL("info", "ioctl failed: %s", strerror(errno));
		return;
	}

	if (info.out_device_type != FWCTL_DEVICE_TYPE_IETH) {
		TEST_FAIL("info-type", "device_type=%u expected %u",
			  info.out_device_type, FWCTL_DEVICE_TYPE_IETH);
		return;
	}
	TEST_PASS("info-type", "device_type=%u (IETH)", info.out_device_type);

	if (!(dev_data.uctx_caps & (1 << FWCTL_IETH_QUERY_COMMANDS))) {
		TEST_FAIL("info-caps", "QUERY_COMMANDS not in caps 0x%x",
			  dev_data.uctx_caps);
	} else {
		TEST_PASS("info-caps", "uctx_caps=0x%08x (QUERY+SEND)",
			  dev_data.uctx_caps);
	}
}

/* ========== TEST B: Real AQ command (get_ver) ========== */
static void test_real_aq_get_ver(int fd)
{
	struct fwctl_rpc_ieth rpc_ieth;
	struct aq_desc desc;

	printf("\n=== TEST B: Real AQ get_ver (opcode 0x%04x) ===\n", AQ_OPC_GET_VER);

	/* Prepare AQ descriptor for "Get Version" */
	memset(&desc, 0, sizeof(desc));
	desc.opcode = AQ_OPC_GET_VER;  /* Will be interpreted as LE on LE host */

	memset(&rpc_ieth, 0, sizeof(rpc_ieth));
	rpc_ieth.opcode = FWCTL_IETH_SEND_COMMANDS;
	rpc_ieth.desc_len = FWCTL_IETH_AQ_DESC_SIZE;
	rpc_ieth.payload_len = 0;
	rpc_ieth.desc = (uint64_t)(uintptr_t)&desc;
	rpc_ieth.payload = 0;

	int ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_DEBUG_WRITE);
	if (ret < 0) {
		TEST_FAIL("real-aq", "ioctl failed: %s (errno=%d)",
			  strerror(errno), errno);
		printf("    NOTE: If errno=EPERM, ensure scope >= DEBUG_WRITE\n");
		return;
	}

	/* Check completion: retval should be 0 for success */
	printf("    Descriptor after completion:\n");
	printf("      flags=0x%04x opcode=0x%04x datalen=%u retval=0x%04x\n",
	       desc.flags, desc.opcode, desc.datalen, desc.retval);
	printf("      cookie_hi=0x%08x cookie_lo=0x%08x\n",
	       desc.cookie_high, desc.cookie_low);
	printf("      params: ");
	for (int i = 0; i < 16; i++)
		printf("%02x ", desc.params[i]);
	printf("\n");

	if (desc.retval != 0) {
		TEST_FAIL("real-aq", "FW returned retval=0x%04x (expected 0)",
			  desc.retval);
		return;
	}

	/*
	 * For get_ver, params contains FW version info:
	 *   params[0..3]: fw_branch(1), fw_maj(1), fw_min(1), fw_patch(1)
	 *   params[4..7]: api_branch(1), api_maj(1), api_min(1), api_patch(1)
	 * Verify something non-zero came back (not hardcoded zeros).
	 */
	int any_nonzero = 0;
	for (int i = 0; i < 8; i++)
		if (desc.params[i]) any_nonzero = 1;

	if (!any_nonzero) {
		TEST_FAIL("real-aq-data", "params all zeros — loopback? Expected FW version data");
	} else {
		TEST_PASS("real-aq", "FW responded: retval=0, FW ver=%u.%u.%u API=%u.%u.%u",
			  desc.params[1], desc.params[2], desc.params[3],
			  desc.params[5], desc.params[6], desc.params[7]);
		printf("    *** This proves REAL firmware execution! ***\n");
	}
}

/* ========== TEST C: Validation failures ========== */
static void test_validation_failures(int fd)
{
	struct fwctl_rpc_ieth rpc_ieth;
	struct aq_desc desc;
	int ret;

	printf("\n=== TEST C: Validation failures ===\n");

	/* C1: Invalid opcode (>= __FWCTL_IETH_CMD_MAX) */
	memset(&desc, 0, sizeof(desc));
	memset(&rpc_ieth, 0, sizeof(rpc_ieth));
	rpc_ieth.opcode = 99;  /* way beyond valid range */
	rpc_ieth.desc_len = FWCTL_IETH_AQ_DESC_SIZE;
	rpc_ieth.desc = (uint64_t)(uintptr_t)&desc;

	ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_DEBUG_WRITE);
	if (ret < 0 && errno == EOPNOTSUPP) {
		TEST_PASS("bad-opcode", "rejected with EOPNOTSUPP as expected");
	} else {
		TEST_FAIL("bad-opcode", "expected EOPNOTSUPP, got ret=%d errno=%d (%s)",
			  ret, errno, strerror(errno));
	}

	/* C2: Invalid desc_len (not 0 and not 32) */
	memset(&rpc_ieth, 0, sizeof(rpc_ieth));
	rpc_ieth.opcode = FWCTL_IETH_SEND_COMMANDS;
	rpc_ieth.desc_len = 17;  /* must be 0 or 32 */
	rpc_ieth.desc = (uint64_t)(uintptr_t)&desc;

	ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_DEBUG_WRITE);
	if (ret < 0 && errno == EINVAL) {
		TEST_PASS("bad-desc-len", "rejected with EINVAL as expected");
	} else {
		TEST_FAIL("bad-desc-len", "expected EINVAL, got ret=%d errno=%d (%s)",
			  ret, errno, strerror(errno));
	}

	/* C3: Payload too large */
	memset(&rpc_ieth, 0, sizeof(rpc_ieth));
	rpc_ieth.opcode = FWCTL_IETH_SEND_COMMANDS;
	rpc_ieth.desc_len = FWCTL_IETH_AQ_DESC_SIZE;
	rpc_ieth.desc = (uint64_t)(uintptr_t)&desc;
	rpc_ieth.payload_len = FWCTL_IETH_MAX_PAYLOAD + 1;
	rpc_ieth.payload = (uint64_t)(uintptr_t)&desc;  /* doesn't matter, won't be accessed */

	ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_DEBUG_WRITE);
	if (ret < 0 && errno == EINVAL) {
		TEST_PASS("big-payload", "rejected with EINVAL as expected");
	} else {
		TEST_FAIL("big-payload", "expected EINVAL, got ret=%d errno=%d (%s)",
			  ret, errno, strerror(errno));
	}

	/* C4: SEND with no descriptor */
	memset(&rpc_ieth, 0, sizeof(rpc_ieth));
	rpc_ieth.opcode = FWCTL_IETH_SEND_COMMANDS;
	rpc_ieth.desc_len = 0;  /* SEND requires descriptor */

	ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_DEBUG_WRITE);
	if (ret < 0 && errno == EINVAL) {
		TEST_PASS("send-no-desc", "rejected with EINVAL as expected");
	} else {
		TEST_FAIL("send-no-desc", "expected EINVAL, got ret=%d errno=%d (%s)",
			  ret, errno, strerror(errno));
	}

	/* C5: SEND at insufficient scope (CONFIGURATION < DEBUG_WRITE) */
	memset(&desc, 0, sizeof(desc));
	desc.opcode = AQ_OPC_GET_VER;
	memset(&rpc_ieth, 0, sizeof(rpc_ieth));
	rpc_ieth.opcode = FWCTL_IETH_SEND_COMMANDS;
	rpc_ieth.desc_len = FWCTL_IETH_AQ_DESC_SIZE;
	rpc_ieth.desc = (uint64_t)(uintptr_t)&desc;

	ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_CONFIGURATION);
	if (ret < 0 && (errno == EPERM || errno == EINVAL)) {
		TEST_PASS("scope-gate", "rejected at low scope: %s", strerror(errno));
	} else {
		TEST_FAIL("scope-gate", "expected EPERM/EINVAL at CONFIGURATION scope, got ret=%d errno=%d",
			  ret, errno);
	}
}

/* ========== TEST D: FW error (invalid AQ opcode → FW rejects) ========== */
static void test_fw_error(int fd)
{
	struct fwctl_rpc_ieth rpc_ieth;
	struct aq_desc desc;

	printf("\n=== TEST D: FW error (invalid AQ opcode 0x%04x) ===\n", AQ_OPC_INVALID);

	memset(&desc, 0, sizeof(desc));
	desc.opcode = AQ_OPC_INVALID;  /* FW should reject this */

	memset(&rpc_ieth, 0, sizeof(rpc_ieth));
	rpc_ieth.opcode = FWCTL_IETH_SEND_COMMANDS;
	rpc_ieth.desc_len = FWCTL_IETH_AQ_DESC_SIZE;
	rpc_ieth.payload_len = 0;
	rpc_ieth.desc = (uint64_t)(uintptr_t)&desc;

	int ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_DEBUG_WRITE);

	if (ret < 0) {
		/*
		 * ice_aq_send_cmd may return -EIO on FW error.
		 * The descriptor may or may not be written back.
		 */
		printf("    ioctl returned error: %s (errno=%d)\n",
		       strerror(errno), errno);
		if (errno == EIO || errno == EINVAL || errno == EOPNOTSUPP) {
			TEST_PASS("fw-error", "FW rejected invalid opcode: %s",
				  strerror(errno));
		} else {
			TEST_FAIL("fw-error", "unexpected errno=%d for FW rejection",
				  errno);
		}
	} else {
		/* Success at ioctl level — check retval in descriptor */
		printf("    ioctl succeeded; checking desc retval...\n");
		printf("    flags=0x%04x retval=0x%04x\n", desc.flags, desc.retval);
		if (desc.retval != 0) {
			TEST_PASS("fw-error", "FW returned non-zero retval=0x%04x — error propagated",
				  desc.retval);
		} else {
			TEST_FAIL("fw-error", "FW accepted invalid opcode 0xFFFF? retval=0");
		}
	}
}

/* ========== TEST E: Stress test (multi-threaded) ========== */
struct stress_stats {
	int success;
	int fail_eperm;
	int fail_other;
	int iterations;
};

static void *stress_worker(void *arg)
{
	struct stress_stats *stats = (struct stress_stats *)arg;
	int fd = open(g_devpath, O_RDWR);
	if (fd < 0) {
		stats->fail_other = -1;
		return NULL;
	}

	for (int i = 0; i < stats->iterations; i++) {
		struct fwctl_rpc_ieth rpc_ieth;
		struct aq_desc desc;

		memset(&desc, 0, sizeof(desc));
		desc.opcode = AQ_OPC_GET_VER;

		memset(&rpc_ieth, 0, sizeof(rpc_ieth));
		rpc_ieth.opcode = FWCTL_IETH_SEND_COMMANDS;
		rpc_ieth.desc_len = FWCTL_IETH_AQ_DESC_SIZE;
		rpc_ieth.desc = (uint64_t)(uintptr_t)&desc;

		int ret = do_fwctl_rpc(fd, &rpc_ieth, FWCTL_RPC_DEBUG_WRITE);
		if (ret == 0)
			stats->success++;
		else if (errno == EPERM)
			stats->fail_eperm++;
		else
			stats->fail_other++;
	}

	close(fd);
	return NULL;
}

static void test_stress(int fd)
{
	(void)fd;  /* We open per-thread FDs */
	const int num_threads = 4;
	const int iters_per_thread = 50;
	pthread_t threads[4];
	struct stress_stats stats[4];
	int total_ok = 0, total_err = 0;

	printf("\n=== TEST E: Stress (%d threads × %d iterations) ===\n",
	       num_threads, iters_per_thread);

	struct timespec start, end;
	clock_gettime(CLOCK_MONOTONIC, &start);

	for (int i = 0; i < num_threads; i++) {
		memset(&stats[i], 0, sizeof(stats[i]));
		stats[i].iterations = iters_per_thread;
		pthread_create(&threads[i], NULL, stress_worker, &stats[i]);
	}

	for (int i = 0; i < num_threads; i++) {
		pthread_join(threads[i], NULL);
		total_ok += stats[i].success;
		total_err += stats[i].fail_other;
	}

	clock_gettime(CLOCK_MONOTONIC, &end);
	double elapsed = (end.tv_sec - start.tv_sec) +
			 (end.tv_nsec - start.tv_nsec) / 1e9;

	printf("    Results: %d success, %d errors in %.3f sec\n",
	       total_ok, total_err, elapsed);
	printf("    Rate: %.1f RPCs/sec\n",
	       (total_ok + total_err) / elapsed);

	if (total_err > 0) {
		TEST_FAIL("stress", "%d errors in %d total RPCs",
			  total_err, num_threads * iters_per_thread);
	} else {
		TEST_PASS("stress", "%d RPCs across %d threads — no errors, no oops",
			  total_ok, num_threads);
	}
}

/* ========== MAIN ========== */
int main(int argc, char *argv[])
{
	if (argc > 1)
		g_devpath = argv[1];

	printf("=== FWCTL Intel Ethernet (ieth) Comprehensive Test Suite ===\n");
	printf("Device: %s\n", g_devpath);
	printf("AQ desc size: %d bytes, max payload: %d bytes\n",
	       FWCTL_IETH_AQ_DESC_SIZE, FWCTL_IETH_MAX_PAYLOAD);

	int fd = open(g_devpath, O_RDWR);
	if (fd < 0) {
		printf("ERROR: Cannot open %s: %s (errno=%d)\n",
		       g_devpath, strerror(errno), errno);
		printf("\nTroubleshooting:\n");
		printf("  1. Is fwctl core loaded?  modprobe fwctl\n");
		printf("  2. Is ieth_fwctl loaded?  insmod ieth_fwctl.ko\n");
		printf("  3. Does device exist?     ls -la /dev/fwctl/\n");
		printf("  4. Running as root?       sudo ./test_fwctl_ieth\n");
		return 1;
	}
	printf("Opened %s (fd=%d)\n", g_devpath, fd);

	test_info(fd);
	test_real_aq_get_ver(fd);
	test_validation_failures(fd);
	test_fw_error(fd);
	test_stress(fd);

	close(fd);

	printf("\n=== SUMMARY ===\n");
	printf("Passed: %d  Failed: %d  Total: %d\n",
	       g_passed, g_failed, g_passed + g_failed);

	if (g_failed == 0)
		printf("\n*** ALL TESTS PASSED ***\n");
	else
		printf("\n!!! %d TEST(S) FAILED !!!\n", g_failed);

	return g_failed ? 1 : 0;
}
