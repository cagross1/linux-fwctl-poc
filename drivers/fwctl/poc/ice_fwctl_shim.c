// SPDX-License-Identifier: GPL-2.0
/*
 * ice_fwctl_shim - PoC AdminQ shim for fwctl on ice E800-series
 *
 * Build requirements:
 *   - CONFIG_PCI, CONFIG_FWCTL, CONFIG_ICE, CONFIG_KPROBES
 *   - x86_64 (struct offsets are kernel-version-specific; see ICE_PF_HW_OFFSET)
 *
 * This module creates the ice.fwctl auxiliary device and provides a real
 * firmware AdminQ send path by resolving ice_aq_send_cmd at runtime and
 * calling it with the ice PF's hardware context.
 *
 * The stock 6.12 ice driver does not export ice_aq_send_cmd or create a
 * fwctl auxiliary device. This shim bridges both gaps for PoC testing by:
 *   1. Finding the ice PF via pci_get_drvdata()
 *   2. Resolving ice_aq_send_cmd via kprobe symbol lookup
 *   3. Locating struct ice_hw at a known BTF-derived offset within ice_pf
 *   4. Calling ice_aq_send_cmd via a function pointer
 *
 * IBT note: On kernels with CONFIG_X86_KERNEL_IBT, static functions have
 * their endbr64 sealed to NOP4 at module load time. Indirect calls to such
 * functions trigger a #CP fault. unseal_endbr64() restores the real endbr64
 * via a vmap writable page alias so normal indirect calls succeed.
 *
 * In production, ice itself creates the fwctl aux device and sets the send
 * pointer directly (ice_plug_fwctl / ice_ctlq_fwctl_req). This shim is not
 * needed on 7.1+ kernels with native ice fwctl support.
 */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/kprobes.h>
#include <linux/auxiliary_bus.h>
#include <linux/vmalloc.h>
#include <linux/intel/libie/dev.h>

/*
 * Offset of struct ice_hw within struct ice_pf.
 * Determined via BTF on 6.12.0-211.7.1.el10_2.x86_64:
 *   bpftool btf dump file /sys/kernel/btf/ice | grep "'hw'"
 *   → bits_offset=47040 → byte offset = 5880
 * Verify with: bpftool btf dump file /sys/kernel/btf/ice | grep -A1 "'hw'"
 */
#define ICE_PF_HW_OFFSET	5880

/* AQ descriptor size: struct libie_aq_desc is 32 bytes */
#define AQ_DESC_SIZE		32

/* Module parameters */
static unsigned int fwctl_domain;
static unsigned int fwctl_bus    = 0x45;
static unsigned int fwctl_devfn  = PCI_DEVFN(0, 0);
static bool use_loopback;

module_param(fwctl_bus, uint, 0444);
MODULE_PARM_DESC(fwctl_bus, "PCI bus of ice device (default: 0x45)");
module_param(fwctl_devfn, uint, 0444);
MODULE_PARM_DESC(fwctl_devfn, "PCI devfn of ice device (default: 0)");
module_param(use_loopback, bool, 0644);
MODULE_PARM_DESC(use_loopback, "Use loopback instead of real AQ (default: false)");

static struct libie_ieth_dev shim_idev;
static struct pci_dev *shim_pdev;

/* Resolved ice internals — populated at module init */
static void *ice_pf_ptr;	/* struct ice_pf * */
static void *ice_hw_ptr;	/* &pf->hw */

/* Resolved entry point of ice_aq_send_cmd (endbr64 restored if IBT) */
static void *real_ice_aq_send_cmd_addr;

/* Function pointer type for ice_aq_send_cmd */
typedef int (*ice_aq_send_fn_t)(void *hw, void *desc, void *buf,
				u16 buf_size, void *cd);

/*
 * Unseal a function's endbr64 instruction.
 *
 * On x86_64 with CONFIG_X86_KERNEL_IBT, static functions have their endbr64
 * sealed (patched to NOP4) at module load time. This makes them uncallable
 * through indirect calls (triggers #CP fault).
 *
 * Restore the original endbr64 (f3 0f 1e fa) by creating a writable page
 * alias via vmap. The original page stays RO+X; only the alias is writable,
 * so there is no W^X violation. sync_core() ensures all CPUs see the update.
 */
#ifdef CONFIG_X86_KERNEL_IBT
static void *unseal_endbr64(void *kprobe_addr)
{
	static const u8 endbr64_bytes[] = { 0xf3, 0x0f, 0x1e, 0xfa };
	unsigned long offset;
	struct page *page;
	void *func_entry;
	void *writable;

	/*
	 * On IBT kernels, kprobe attaches past the sealed 4-byte NOP4.
	 * The real function entry (where endbr64 was) is 4 bytes before.
	 */
	func_entry = kprobe_addr - 4;

	page = vmalloc_to_page(func_entry);
	if (!page) {
		pr_err("ice_fwctl_shim: vmalloc_to_page failed for %px\n",
		       func_entry);
		return NULL;
	}

	offset = offset_in_page(func_entry);
	writable = vmap(&page, 1, VM_MAP, PAGE_KERNEL);
	if (!writable) {
		pr_err("ice_fwctl_shim: vmap failed\n");
		return NULL;
	}

	memcpy(writable + offset, endbr64_bytes, 4);
	vunmap(writable);
	sync_core();

	pr_info("ice_fwctl_shim: restored endbr64 at %px\n", func_entry);
	return func_entry;
}
#else
static void *unseal_endbr64(void *kprobe_addr)
{
	/* No IBT — kprobe addr is the real entry point */
	return kprobe_addr;
}
#endif

/*
 * Resolve a non-exported symbol address via kprobe lookup.
 * On IBT kernels the returned address is func+4 (past the sealed NOP4);
 * pass it through unseal_endbr64() before using as a call target.
 */
static void *resolve_symbol(const char *name)
{
	struct kprobe kp = { .symbol_name = name };
	void *addr;
	int ret;

	ret = register_kprobe(&kp);
	if (ret < 0)
		return NULL;
	addr = (void *)kp.addr;
	unregister_kprobe(&kp);
	return addr;
}

/*
 * Validate that the computed ice_hw pointer is sane by checking:
 *   hw->hw_addr (offset 0) is non-NULL  (BAR0 iomap)
 *   hw->back    (offset 8) points back to ice_pf
 */
static bool validate_hw_ptr(void *pf, void *hw)
{
	void *hw_addr_val = *(void **)hw;
	void *back_val    = *(void **)((char *)hw + 8);

	if (!hw_addr_val) {
		pr_err("ice_fwctl_shim: hw->hw_addr is NULL\n");
		return false;
	}
	if (back_val != pf) {
		pr_err("ice_fwctl_shim: hw->back=%px != pf=%px — offset mismatch\n",
		       back_val, pf);
		return false;
	}
	pr_info("ice_fwctl_shim: hw validated: hw_addr=%px, back=pf ✓\n",
		hw_addr_val);
	return true;
}

/*
 * Real AdminQ send: call ice_aq_send_cmd with the resolved hw pointer.
 */
static int real_fwctl_send(struct libie_ieth_dev *ieth, void *desc,
			   size_t desc_len, void *in, size_t in_len,
			   size_t out_len)
{
	u16 retval;
	int ret;

	if (desc_len != AQ_DESC_SIZE) {
		pr_warn("ice_fwctl_shim: bad desc_len %zu (expected %d)\n",
			desc_len, AQ_DESC_SIZE);
		return -EINVAL;
	}

	ret = ((ice_aq_send_fn_t)real_ice_aq_send_cmd_addr)(ice_hw_ptr, desc,
							    in, (u16)in_len,
							    NULL);
	retval = le16_to_cpu(*(__le16 *)((u8 *)desc + 6));
	pr_debug("ice_fwctl_shim: AQ done: opcode=0x%04x ret=%d retval=0x%04x\n",
		 le16_to_cpu(*(__le16 *)((u8 *)desc + 2)), ret, retval);
	return ret;
}

/*
 * Loopback send (debug/fallback): echo descriptor back, simulate success.
 */
static int loopback_fwctl_send(struct libie_ieth_dev *ieth, void *desc,
			       size_t desc_len, void *in, size_t in_len,
			       size_t out_len)
{
	pr_debug("ice_fwctl_shim: LOOPBACK: desc_len=%zu in_len=%zu\n",
		 desc_len, in_len);
	if (desc && desc_len >= 8) {
		*(__le16 *)((u8 *)desc + 6) = 0;
		*(__le16 *)((u8 *)desc + 0) |= cpu_to_le16(1);
	}
	return 0;
}

static int shim_fwctl_send(struct libie_ieth_dev *ieth, void *desc,
			   size_t desc_len, void *in, size_t in_len,
			   size_t out_len)
{
	if (use_loopback || !real_ice_aq_send_cmd_addr)
		return loopback_fwctl_send(ieth, desc, desc_len, in, in_len,
					   out_len);
	return real_fwctl_send(ieth, desc, desc_len, in, in_len, out_len);
}

static void shim_aux_release(struct device *dev)
{
}

static int __init ice_fwctl_shim_init(void)
{
	void *kprobe_addr;
	int ret;

	shim_pdev = pci_get_domain_bus_and_slot(fwctl_domain, fwctl_bus,
						fwctl_devfn);
	if (!shim_pdev) {
		pr_err("ice_fwctl_shim: PCI %04x:%02x:%02x.%u not found\n",
		       fwctl_domain, fwctl_bus,
		       PCI_SLOT(fwctl_devfn), PCI_FUNC(fwctl_devfn));
		return -ENODEV;
	}
	pr_info("ice_fwctl_shim: found %s [%04x:%04x]\n",
		pci_name(shim_pdev), shim_pdev->vendor, shim_pdev->device);

	ice_pf_ptr = pci_get_drvdata(shim_pdev);
	if (!ice_pf_ptr) {
		pr_err("ice_fwctl_shim: pci_get_drvdata NULL — ice not bound?\n");
		ret = -ENODEV;
		goto put_pdev;
	}

	ice_hw_ptr = (char *)ice_pf_ptr + ICE_PF_HW_OFFSET;
	if (!validate_hw_ptr(ice_pf_ptr, ice_hw_ptr)) {
		pr_err("ice_fwctl_shim: hw pointer validation FAILED\n");
		ret = -EINVAL;
		goto put_pdev;
	}

	kprobe_addr = resolve_symbol("ice_aq_send_cmd");
	if (!kprobe_addr) {
		pr_warn("ice_fwctl_shim: cannot resolve ice_aq_send_cmd — loopback only\n");
		use_loopback = true;
	} else {
		real_ice_aq_send_cmd_addr = unseal_endbr64(kprobe_addr);
		if (!real_ice_aq_send_cmd_addr) {
			pr_warn("ice_fwctl_shim: unseal failed — loopback only\n");
			use_loopback = true;
		} else {
			pr_info("ice_fwctl_shim: ice_aq_send_cmd at %px (endbr64 ready)\n",
				real_ice_aq_send_cmd_addr);
		}
	}
	pr_info("ice_fwctl_shim: mode=%s\n",
		use_loopback ? "LOOPBACK" : "REAL_AQ");

	memset(&shim_idev, 0, sizeof(shim_idev));
	shim_idev.type       = LIBIE_IETH_ICE;
	shim_idev.fwctl.send = shim_fwctl_send;

	shim_idev.aux.name        = "fwctl";
	shim_idev.aux.id          = 0;
	shim_idev.aux.dev.parent  = &shim_pdev->dev;
	shim_idev.aux.dev.release = shim_aux_release;

	ret = auxiliary_device_init(&shim_idev.aux);
	if (ret) {
		pr_err("ice_fwctl_shim: auxiliary_device_init failed: %d\n", ret);
		goto put_pdev;
	}

	ret = __auxiliary_device_add(&shim_idev.aux, "ice");
	if (ret) {
		pr_err("ice_fwctl_shim: auxiliary_device_add failed: %d\n", ret);
		goto uninit_aux;
	}

	pr_info("ice_fwctl_shim: ice.fwctl aux device registered\n");
	return 0;

uninit_aux:
	auxiliary_device_uninit(&shim_idev.aux);
put_pdev:
	pci_dev_put(shim_pdev);
	return ret;
}

static void __exit ice_fwctl_shim_exit(void)
{
	auxiliary_device_delete(&shim_idev.aux);
	auxiliary_device_uninit(&shim_idev.aux);
	pci_dev_put(shim_pdev);
	pr_info("ice_fwctl_shim: ice.fwctl aux device removed\n");
}

module_init(ice_fwctl_shim_init);
module_exit(ice_fwctl_shim_exit);

MODULE_DESCRIPTION("PoC AdminQ shim for fwctl on ice E800-series");
MODULE_AUTHOR("Intel fwctl PoC");
MODULE_LICENSE("GPL");
