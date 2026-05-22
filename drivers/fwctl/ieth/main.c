// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2026, Intel Corporation
 */
#include <linux/auxiliary_bus.h>
#include <linux/fwctl.h>
#include <linux/intel/libie/dev.h>
#include <uapi/fwctl/fwctl.h>
#include <uapi/fwctl/ieth.h>

#define IETHCTL_LOG_PREFIX "ieth_fwctl: "

struct iethctl_uctx {
	struct fwctl_uctx uctx;
	u32 uctx_caps;
};

struct iethctl_dev {
	struct fwctl_device fwctl;
	struct libie_ieth_dev *ieth_dev;
};
DEFINE_FREE(iethctl, struct iethctl_dev *, if (_T) fwctl_put(&_T->fwctl));

static int iethctl_open_uctx(struct fwctl_uctx *uctx)
{
	struct iethctl_uctx *iethctl_uctx =
		container_of(uctx, struct iethctl_uctx, uctx);

	iethctl_uctx->uctx_caps = BIT(FWCTL_IETH_QUERY_COMMANDS) |
				  BIT(FWCTL_IETH_SEND_COMMANDS);
	return 0;
}

static void iethctl_close_uctx(struct fwctl_uctx *uctx)
{
}

static void *iethctl_info(struct fwctl_uctx *uctx, size_t *length)
{
	struct iethctl_uctx *iethctl_uctx =
		container_of(uctx, struct iethctl_uctx, uctx);
	struct fwctl_info_ieth *info;

	info = kzalloc_obj(*info);
	if (!info)
		return ERR_PTR(-ENOMEM);

	info->uctx_caps = iethctl_uctx->uctx_caps;

	*length = sizeof(*info);
	return info;
}

static bool iethctl_validate_rpc(const struct fwctl_rpc_ieth *rpc,
				 enum fwctl_rpc_scope scope)
{
	/* Validate opcode is within supported range */
	if (rpc->opcode >= __FWCTL_IETH_CMD_MAX) {
		pr_debug(IETHCTL_LOG_PREFIX "rejected: opcode %u >= max %u\n",
			 rpc->opcode, __FWCTL_IETH_CMD_MAX);
		return false;
	}

	/*
	 * Descriptor must be exactly FWCTL_IETH_AQ_DESC_SIZE (32 bytes)
	 * if present, or 0 for query-only operations.
	 */
	if (rpc->desc_len && rpc->desc_len != FWCTL_IETH_AQ_DESC_SIZE) {
		pr_debug(IETHCTL_LOG_PREFIX "rejected: desc_len %u != %u\n",
			 rpc->desc_len, FWCTL_IETH_AQ_DESC_SIZE);
		return false;
	}

	/* Payload cannot exceed maximum */
	if (rpc->payload_len > FWCTL_IETH_MAX_PAYLOAD) {
		pr_debug(IETHCTL_LOG_PREFIX "rejected: payload_len %u > max %u\n",
			 rpc->payload_len, FWCTL_IETH_MAX_PAYLOAD);
		return false;
	}

	/* Pointer/length consistency: length > 0 requires non-NULL pointer */
	if (rpc->desc_len && !rpc->desc) {
		pr_debug(IETHCTL_LOG_PREFIX "rejected: desc_len %u but desc ptr NULL\n",
			 rpc->desc_len);
		return false;
	}
	if (rpc->payload_len && !rpc->payload) {
		pr_debug(IETHCTL_LOG_PREFIX "rejected: payload_len %u but payload ptr NULL\n",
			 rpc->payload_len);
		return false;
	}

	/*
	 * SEND_COMMANDS requires a descriptor (it's the AQ command).
	 * QUERY_COMMANDS may or may not have a descriptor.
	 */
	if (rpc->opcode == FWCTL_IETH_SEND_COMMANDS && !rpc->desc_len) {
		pr_debug(IETHCTL_LOG_PREFIX "rejected: SEND requires descriptor\n");
		return false;
	}

	/*
	 * Scope gating: SEND_COMMANDS requires at least DEBUG_WRITE scope.
	 * QUERY_COMMANDS is allowed at CONFIGURATION scope.
	 * TODO: Implement finer-grained opcode→scope mapping per AQ opcode.
	 */
	if (rpc->opcode == FWCTL_IETH_SEND_COMMANDS &&
	    scope < FWCTL_RPC_DEBUG_WRITE) {
		pr_debug(IETHCTL_LOG_PREFIX "rejected: SEND requires scope >= DEBUG_WRITE (got %u)\n",
			 scope);
		return false;
	}

	return true;
}

static void *iethctl_fw_rpc(struct fwctl_uctx *uctx, enum fwctl_rpc_scope scope,
			    void *rpc_in, size_t in_len, size_t *out_len)
{
	struct iethctl_dev *ctldev =
		container_of(uctx->fwctl, struct iethctl_dev, fwctl);
	struct libie_ieth_dev *ieth_dev = ctldev->ieth_dev;
	struct fwctl_rpc_ieth *rpc = rpc_in;
	void *buff = NULL, *desc = NULL;
	size_t buff_size;
	int ret;

	/* Basic struct size check */
	if (in_len < sizeof(struct fwctl_rpc_ieth))
		return ERR_PTR(-EINVAL);

	pr_debug(IETHCTL_LOG_PREFIX "fw_rpc: opcode=%u scope=%u desc_len=%u payload_len=%u\n",
		 rpc->opcode, scope, rpc->desc_len, rpc->payload_len);

	if (!iethctl_validate_rpc(rpc, scope)) {
		/* Determine specific error: invalid opcode vs invalid params */
		if (rpc->opcode >= __FWCTL_IETH_CMD_MAX)
			return ERR_PTR(-EOPNOTSUPP);
		if (rpc->desc_len && rpc->desc_len != FWCTL_IETH_AQ_DESC_SIZE)
			return ERR_PTR(-EINVAL);
		if (rpc->payload_len > FWCTL_IETH_MAX_PAYLOAD)
			return ERR_PTR(-EINVAL);
		if (rpc->opcode == FWCTL_IETH_SEND_COMMANDS &&
		    scope < FWCTL_RPC_DEBUG_WRITE)
			return ERR_PTR(-EPERM);
		return ERR_PTR(-EINVAL);
	}

	/* Ensure send callback is registered */
	if (!ieth_dev->fwctl.send) {
		pr_warn_once(IETHCTL_LOG_PREFIX "no send callback registered\n");
		return ERR_PTR(-EOPNOTSUPP);
	}

	buff_size = rpc->payload_len;
	if (buff_size) {
		buff = kzalloc(buff_size, GFP_KERNEL);
		if (!buff)
			return ERR_PTR(-ENOMEM);

		if (copy_from_user(buff, u64_to_user_ptr(rpc->payload),
				   rpc->payload_len)) {
			ret = -EFAULT;
			goto free_buff;
		}
	}

	if (rpc->desc_len) {
		desc = kzalloc(rpc->desc_len, GFP_KERNEL);
		if (!desc) {
			ret = -ENOMEM;
			goto free_buff;
		}

		if (copy_from_user(desc, u64_to_user_ptr(rpc->desc),
				   rpc->desc_len)) {
			ret = -EFAULT;
			goto free_desc;
		}
	}

	ret = ieth_dev->fwctl.send(ieth_dev, desc, rpc->desc_len, buff,
				   rpc->payload_len, buff_size);

	pr_debug(IETHCTL_LOG_PREFIX "send returned: %d\n", ret);

	if (ret)
		goto free_desc;

	/* Write back descriptor (contains completion status from FW) */
	if (rpc->desc_len) {
		if (copy_to_user(u64_to_user_ptr(rpc->desc), desc,
				 rpc->desc_len)) {
			ret = -EFAULT;
			goto free_desc;
		}
	}

	/* Write back payload (may contain response data from FW) */
	if (rpc->payload_len) {
		if (copy_to_user(u64_to_user_ptr(rpc->payload), buff,
				 rpc->payload_len)) {
			ret = -EFAULT;
			goto free_desc;
		}
	}

free_desc:
	kfree(desc);
free_buff:
	kfree(buff);

	if (ret)
		return ERR_PTR(ret);

	/*
	 * All data transfer is handled via the nested user pointers in
	 * fwctl_rpc_ieth. Tell the core there's no separate output buffer
	 * to copy back — this prevents OOB reads on the inbuf allocation.
	 */
	*out_len = 0;
	return rpc;
}

static const struct fwctl_ops iethctl_ops = {
	.device_type = FWCTL_DEVICE_TYPE_IETH,
	.uctx_size = sizeof(struct iethctl_uctx),
	.open_uctx = iethctl_open_uctx,
	.close_uctx = iethctl_close_uctx,
	.info = iethctl_info,
	.fw_rpc = iethctl_fw_rpc,
};

static int iethctl_probe(struct auxiliary_device *adev,
			 const struct auxiliary_device_id *id)
{
	struct iethctl_dev *ctldev __free(iethctl) =
		fwctl_alloc_device(&adev->dev, &iethctl_ops, struct iethctl_dev,
				   fwctl);
	struct libie_ieth_dev *ieth_dev =
		container_of(adev, struct libie_ieth_dev, aux);
	int ret;

	if (!ctldev)
		return -ENOMEM;

	ctldev->ieth_dev = ieth_dev;

	ret = fwctl_register(&ctldev->fwctl);
	if (ret)
		return ret;

	auxiliary_set_drvdata(adev, no_free_ptr(ctldev));
	return 0;
}

static void iethctl_remove(struct auxiliary_device *adev)
{
	struct iethctl_dev *ctldev = auxiliary_get_drvdata(adev);

	fwctl_unregister(&ctldev->fwctl);
	fwctl_put(&ctldev->fwctl);
}

static const struct auxiliary_device_id iethctl_id_table[] = {
	{ .name = "ice.fwctl", },
	{ .name = "ixd.fwctl", },
	{}
};
MODULE_DEVICE_TABLE(auxiliary, iethctl_id_table);

static struct auxiliary_driver iethctl_driver = {
	.name = "ieth_fwctl",
	.probe = iethctl_probe,
	.remove = iethctl_remove,
	.id_table = iethctl_id_table,
};

module_auxiliary_driver(iethctl_driver);

MODULE_IMPORT_NS("FWCTL");
MODULE_DESCRIPTION("Intel Ethernet fwctl driver");
MODULE_AUTHOR("Michal Swiatkowski <michal.swiatkowski@linux.intel.com>");
MODULE_LICENSE("GPL");
