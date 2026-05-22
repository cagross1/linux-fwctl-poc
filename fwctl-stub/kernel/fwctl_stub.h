/* SPDX-License-Identifier: GPL-2.0 */
/*
 * fwctl_stub.h - Kernel-internal definitions for the fwctl_stub module.
 *
 * Requires Linux >= 6.12 with CONFIG_FWCTL=m (in-tree on RHEL 10.2).
 */

#ifndef _FWCTL_STUB_H
#define _FWCTL_STUB_H

#include <linux/fwctl.h>

/**
 * struct stub_fwctl_dev - Driver-private state for the stub fwctl device.
 * @fwctl: Embedded fwctl_device. MUST be the first member (offset 0) as
 *         required by the fwctl_alloc_device() macro's static_assert.
 */
struct stub_fwctl_dev {
	struct fwctl_device fwctl;
};

#endif /* _FWCTL_STUB_H */
