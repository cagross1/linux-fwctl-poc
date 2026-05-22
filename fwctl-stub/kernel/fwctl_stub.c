// SPDX-License-Identifier: GPL-2.0
/*
 * fwctl_stub.c - Stub fwctl driver using the real fwctl framework
 *
 * Requires Linux >= 6.12 with CONFIG_FWCTL=m.
 * Verified on: RHEL 10.2, kernel 6.12.0-211.7.1.el10_2.x86_64
 *
 * Registers a fake fwctl device via a platform_device (no real hardware).
 * /dev/fwctl/fwctl0 is created automatically by the fwctl core.
 * Returns hardcoded simulated responses for four stub RPC opcodes.
 *
 * Build: cd fwctl-poc/kernel && make
 * Load:  sudo modprobe fwctl && sudo insmod fwctl_stub.ko
 * Check: ls /dev/fwctl/ && dmesg | tail -5
 *
 * Reference: drivers/fwctl/pds/main.c in the kernel tree.
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/fwctl.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "fwctl_stub.h"
#include "fwctl_stub_uapi.h"

/*
 * FWCTL_DEVICE_TYPE_STUB — POC-only device type, stored verbatim by the
 * fwctl core and returned to userspace via FWCTL_INFO.out_device_type.
 * Values >= 0x100 don't collide with current upstream entries (MLX5=1,
 * CXL=2).  Fall back to FWCTL_DEVICE_TYPE_CXL if the core ever rejects it.
 */
#define FWCTL_DEVICE_TYPE_STUB  ((enum fwctl_device_type)0x100)

static struct platform_device *stub_pdev;
static struct stub_fwctl_dev  *stub_dev;

/* ── uctx callbacks ──────────────────────────────────────────────── */

static int stub_open_uctx(struct fwctl_uctx *uctx)
{
	pr_info("fwctl_stub: open_uctx\n");
	return 0;
}

static void stub_close_uctx(struct fwctl_uctx *uctx)
{
	pr_info("fwctl_stub: close_uctx\n");
}

/* ── info callback ───────────────────────────────────────────────── */

/*
 * stub_info - Return FWCTL_INFO device-specific data.
 * The fwctl core kvfree()s the returned buffer after copying to userspace.
 */
static void *stub_info(struct fwctl_uctx *uctx, size_t *length)
{
	struct stub_fwctl_info *info;

	info = kzalloc(sizeof(*info), GFP_KERNEL);
	if (!info)
		return ERR_PTR(-ENOMEM);

	info->capabilities = 0x0FU;   /* bits 0-3: opcodes 1-4 supported */
	info->num_opcodes  = 4;

	*length = sizeof(*info);
	return info;
}

/* ── fw_rpc callback ─────────────────────────────────────────────── */

/*
 * stub_fw_rpc - Dispatch an RPC command from userspace.
 *
 * Returns a kzalloc'd response buffer freed by the fwctl core via kvfree().
 * Returns ERR_PTR(-errno) on error.
 */
static void *stub_fw_rpc(struct fwctl_uctx *uctx,
			 enum fwctl_rpc_scope scope,
			 void *rpc_in, size_t in_len,
			 size_t *out_len)
{
	const struct stub_rpc_hdr *hdr = rpc_in;

	if (in_len < sizeof(*hdr))
		return ERR_PTR(-EINVAL);

	pr_info("fwctl_stub: RPC opcode=0x%04x scope=%d\n",
		hdr->opcode, (int)scope);

	switch (hdr->opcode) {

	case STUB_OP_GET_VERSION: {
		struct stub_version_resp *r;

		r = kzalloc(sizeof(*r), GFP_KERNEL);
		if (!r)
			return ERR_PTR(-ENOMEM);
		r->opcode = STUB_OP_GET_VERSION;
		r->major  = 1;
		r->minor  = 0;
		r->patch  = 42;
		strscpy(r->build_id, "fwctl-stub-poc-v1", sizeof(r->build_id));
		*out_len = sizeof(*r);
		return r;
	}

	case STUB_OP_GET_DEVICE_INFO: {
		struct stub_device_info_resp *r;

		r = kzalloc(sizeof(*r), GFP_KERNEL);
		if (!r)
			return ERR_PTR(-ENOMEM);
		r->opcode              = STUB_OP_GET_DEVICE_INFO;
		r->device_id           = 0xDEAD;
		r->vendor_id           = 0x8086;
		r->subsystem_id        = 0x0000;
		r->subsystem_vendor_id = 0x8086;
		r->mac_addr[0] = 0x00; r->mac_addr[1] = 0x1A;
		r->mac_addr[2] = 0x2B; r->mac_addr[3] = 0x3C;
		r->mac_addr[4] = 0x4D; r->mac_addr[5] = 0x5E;
		r->num_pfs = 4;
		r->num_vfs = 16;
		strscpy(r->board_name, "CNIC Scenic Stub", sizeof(r->board_name));
		*out_len = sizeof(*r);
		return r;
	}

	case STUB_OP_GET_NVM_INFO: {
		struct stub_nvm_info_resp *r;

		r = kzalloc(sizeof(*r), GFP_KERNEL);
		if (!r)
			return ERR_PTR(-ENOMEM);
		r->opcode           = STUB_OP_GET_NVM_INFO;
		r->nvm_size         = 16 * 1024 * 1024; /* 16 MB */
		r->nvm_version      = 0x01002AU;         /* 1.0.42 */
		r->nvm_valid        = 1;
		r->rollback_allowed = 1;
		*out_len = sizeof(*r);
		return r;
	}

	case STUB_OP_SET_LED_BLINK: {
		struct stub_led_blink_resp *r;

		if (in_len >= sizeof(struct stub_led_blink_req)) {
			const struct stub_led_blink_req *req = rpc_in;

			pr_info("fwctl_stub: LED blink port=%u dur=%u sec\n",
				req->port, req->duration_sec);
		}
		r = kzalloc(sizeof(*r), GFP_KERNEL);
		if (!r)
			return ERR_PTR(-ENOMEM);
		r->opcode = STUB_OP_SET_LED_BLINK;
		r->status = 0;
		*out_len = sizeof(*r);
		return r;
	}

	default:
		pr_warn("fwctl_stub: unsupported opcode 0x%04x\n",
			hdr->opcode);
		return ERR_PTR(-EOPNOTSUPP);
	}
}

/* ── fwctl_ops ───────────────────────────────────────────────────── */

static const struct fwctl_ops stub_fwctl_ops = {
	.device_type = FWCTL_DEVICE_TYPE_STUB,
	.uctx_size   = sizeof(struct fwctl_uctx),
	.open_uctx   = stub_open_uctx,
	.close_uctx  = stub_close_uctx,
	.info        = stub_info,
	.fw_rpc      = stub_fw_rpc,
};

/* ── Module init / exit ──────────────────────────────────────────── */

static int __init stub_init(void)
{
	int ret;

	/*
	 * 1. Create a platform_device as the parent device.
	 *    In production this would be an auxiliary_device from the IXD
	 *    base driver.
	 */
	stub_pdev = platform_device_register_simple("fwctl_stub", -1,
						    NULL, 0);
	if (IS_ERR(stub_pdev)) {
		ret = PTR_ERR(stub_pdev);
		pr_err("fwctl_stub: platform_device_register failed: %d\n",
		       ret);
		return ret;
	}

	/*
	 * 2. Allocate the combined fwctl_device + driver-private state.
	 *    fwctl_alloc_device() requires struct stub_fwctl_dev.fwctl at
	 *    offset 0 (enforced by static_assert inside the macro).
	 */
	stub_dev = fwctl_alloc_device(&stub_pdev->dev, &stub_fwctl_ops,
				      struct stub_fwctl_dev, fwctl);
	if (!stub_dev) {
		ret = -ENOMEM;
		pr_err("fwctl_stub: fwctl_alloc_device failed\n");
		goto err_pdev;
	}

	/* 3. Register — this creates /dev/fwctl/fwctl0. */
	ret = fwctl_register(&stub_dev->fwctl);
	if (ret) {
		pr_err("fwctl_stub: fwctl_register failed: %d\n", ret);
		goto err_fwctl;
	}

	pr_info("fwctl_stub: registered fwctl device\n");
	return 0;

err_fwctl:
	fwctl_put(&stub_dev->fwctl);
err_pdev:
	platform_device_unregister(stub_pdev);
	return ret;
}

static void __exit stub_exit(void)
{
	fwctl_unregister(&stub_dev->fwctl);
	fwctl_put(&stub_dev->fwctl);
	platform_device_unregister(stub_pdev);
	pr_info("fwctl_stub: unregistered\n");
}

module_init(stub_init);
module_exit(stub_exit);

MODULE_AUTHOR("Intel CNIC Tools Team");
MODULE_DESCRIPTION("Stub fwctl driver for CNIC/Scenic tools POC (platform device, no HW required)");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("FWCTL");
