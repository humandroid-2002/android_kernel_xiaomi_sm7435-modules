#include <linux/export.h>
#include <linux/slab.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/pm_runtime.h>
#include <linux/nls.h>
#include <linux/blk-mq.h>
#include <linux/blkdev.h>
#include <linux/completion.h>
#include <asm/unaligned.h>
#include <scsi/scsi_cmnd.h>
#include <scsi/scsi_common.h>
#include <scsi/scsi_device.h>
#include <ufs/ufshcd.h>
#include <ufs/ufs.h>
#include "mem_interface.h"

#define QUERY_REQ_RETRIES 3

struct uc_string_id {
	u8 len;
	u8 type;
	wchar_t uc[];
} __packed;

static inline char ufshcd_remove_non_printable(u8 ch)
{
	return (ch >= 0x20 && ch <= 0x7e) ? ch : ' ';
}

static int ufs_read_string_desc(struct ufs_hba *hba, u8 desc_index,
				u8 **buf, bool ascii)
{
	struct uc_string_id *uc_str;
	u8 *str = NULL;
	int ret, uc_len;

	if (!hba || !buf)
		return -EINVAL;

	uc_str = kzalloc(QUERY_DESC_MAX_SIZE, GFP_KERNEL);
	if (!uc_str)
		return -ENOMEM;

	pm_runtime_get_sync(hba->dev);
	ret = ufshcd_read_desc_param(hba, QUERY_DESC_IDN_STRING, desc_index, 0,
				     (u8 *)uc_str, QUERY_DESC_MAX_SIZE);
	pm_runtime_put_sync(hba->dev);
	if (ret < 0) {
		dev_err(hba->dev, "Reading String Desc failed after %d retries. err = %d\n",
			QUERY_REQ_RETRIES, ret);
		goto out;
	}

	if (uc_str->len <= QUERY_DESC_HDR_SIZE) {
		dev_dbg(hba->dev, "String Desc is of zero length\n");
		ret = 0;
		goto out;
	}

	if (uc_str->len > QUERY_DESC_MAX_SIZE) {
		ret = -EINVAL;
		goto out;
	}

	uc_len = uc_str->len - QUERY_DESC_HDR_SIZE;
	if (uc_len % sizeof(*uc_str->uc)) {
		dev_err(hba->dev, "String Desc has an odd UTF-16 payload length\n");
		ret = -EINVAL;
		goto out;
	}

	if (ascii) {
		ssize_t ascii_len;
		int i;

		ascii_len = uc_len / sizeof(*uc_str->uc) * 3 + 1;
		str = kzalloc(ascii_len, GFP_KERNEL);
		if (!str) {
			ret = -ENOMEM;
			goto out;
		}

		ret = utf16s_to_utf8s(uc_str->uc, uc_len / sizeof(*uc_str->uc),
				      UTF16_BIG_ENDIAN, str, ascii_len - 1);
		for (i = 0; i < ret; i++)
			str[i] = ufshcd_remove_non_printable(str[i]);
		str[ret++] = '\0';
	} else {
		str = kmemdup(uc_str, uc_str->len, GFP_KERNEL);
		if (!str) {
			ret = -ENOMEM;
			goto out;
		}
		ret = uc_str->len;
	}

out:
	*buf = str;
	kfree(uc_str);
	return ret;
}

int ufs_get_string_desc(struct ufs_hba *hba, void *buf, int size,
			enum device_desc_param pname, bool ascii_std)
{
	u8 index = 0;
	u8 *desc_buf = NULL;
	int ret;

	if (!hba || !buf || size <= 0)
		return -EINVAL;

	memset(buf, 0, size);

	ret = ufs_read_desc_param(hba, QUERY_DESC_IDN_DEVICE, 0, pname,
				  &index, 1);
	if (ret)
		return ret;

	ret = ufs_read_string_desc(hba, index, &desc_buf, ascii_std);
	if (ret > 0 && desc_buf) {
		memcpy(buf, desc_buf, min_t(int, size, ret));
	}

	kfree(desc_buf);
	return ret;
}

int ufs_read_desc_param(struct ufs_hba *hba, enum desc_idn desc_id,
			u8 desc_index, u8 param_offset, void *buf,
			u8 param_size)
{
	u8 desc_buf[8] = {0};
	int ret;

	if (!hba || !buf || !param_size || param_size > sizeof(desc_buf))
		return -EINVAL;

	pm_runtime_get_sync(hba->dev);
	ret = ufshcd_read_desc_param(hba, desc_id, desc_index,
				     param_offset, desc_buf, param_size);
	pm_runtime_put_sync(hba->dev);

	if (ret)
		return -EINVAL;

	switch (param_size) {
	case 1:
		*(u8 *)buf = *desc_buf;
		break;
	case 2:
		*(u16 *)buf = get_unaligned_be16(desc_buf);
		break;
	case 4:
		*(u32 *)buf = get_unaligned_be32(desc_buf);
		break;
	case 8:
		*(u64 *)buf = get_unaligned_be64(desc_buf);
		break;
	default:
		memcpy(buf, desc_buf, param_size);
		break;
	}

	return 0;
}

static int _scsi_execute(struct scsi_device *sdev, const unsigned char *cmd,
			 int data_direction, void *buffer, unsigned int bufflen,
			 unsigned char *sense, struct scsi_sense_hdr *sshdr,
			 int timeout, int retries, int flags,
			 blk_mq_req_flags_t req_flags, int *resid)
{
	struct request *req;
	struct scsi_cmnd *scmd;
	blk_opf_t opf;
	int ret;

	if (!sdev || !sdev->request_queue || !cmd)
		return -EINVAL;

	opf = data_direction == DMA_TO_DEVICE ? REQ_OP_DRV_OUT : REQ_OP_DRV_IN;
	req = scsi_alloc_request(sdev->request_queue, opf, req_flags);
	if (IS_ERR(req))
		return PTR_ERR(req);

	if (bufflen) {
		ret = blk_rq_map_kern(sdev->request_queue, req, buffer,
				      bufflen, GFP_NOIO);
		if (ret)
			goto out;
	}

	scmd = blk_mq_rq_to_pdu(req);
	scmd->cmd_len = COMMAND_SIZE(cmd[0]);
	if (cmd[0] == 0xC0 || cmd[0] == 0xD0)
		scmd->cmd_len = 16;
	memcpy(scmd->cmnd, cmd, scmd->cmd_len);
	scmd->allowed = retries;
	scmd->flags |= flags;
	req->timeout = timeout;
	req->rq_flags |= RQF_QUIET;

	blk_execute_rq(req, true);

	if (unlikely(scmd->resid_len > 0 && scmd->resid_len <= bufflen))
		memset(buffer + bufflen - scmd->resid_len, 0, scmd->resid_len);

	if (resid)
		*resid = scmd->resid_len;
	if (sense && scmd->sense_len)
		memcpy(sense, scmd->sense_buffer, SCSI_SENSE_BUFFERSIZE);
	if (sshdr)
		scsi_normalize_sense(scmd->sense_buffer, scmd->sense_len,
				     sshdr);
	ret = scmd->result;

out:
	blk_mq_free_request(req);
	return ret;
}

int scsi_exec_req(struct scsi_device *sdev,
		  const unsigned char *cmd, int data_direction, void *buffer,
		  unsigned int bufflen, struct scsi_sense_hdr *sshdr,
		  int timeout, int retries, int *resid)
{
	return _scsi_execute(sdev, cmd, data_direction, buffer, bufflen,
			     NULL, sshdr, timeout, retries, 0, BLK_MQ_REQ_PM,
			     resid);
}
