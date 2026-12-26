// SPDX-License-Identifier: GPL-2.0-only
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/compat.h>
#include "../include/uapi/misc/fastrpc.h"
#include "fastrpc_shared.h"
#include "fastrpc_legacy_abi.h"
#include "fastrpc_legacy.h"

struct legacy_file {
	struct mutex lock;
	bool secure;
	u32 dev_minor;
	pid_t tgid_open;
	struct fastrpc_user *fl;
	bool getinfo;
	bool session_info_set;
	bool initialized;
	bool bound;
	u32 cid;
	u32 mode;
	u32 profile;
	bool untrusted_process;
	bool multi_session_support;
	u32 pd_type;
	u32 sharedcb;
	int sessionid;
	bool unsigned_module;
	u32 proc_flags;
	int user_fd;
	int user_size;
	bool user_cfg_valid;
	bool notif_wake;
};

struct legacy_misc {
	struct miscdevice misc;
	bool secure;
};

static struct legacy_misc legacy_devs[2];

static inline u32 legacy_scalar_len(u32 sc)
{
	return ((sc >> 16) & 0xff) + ((sc >> 8) & 0xff) +
	       ((sc >> 4) & 0x0f) + (sc & 0x0f);
}

static u32 legacy_attr_to_modern(u32 attr)
{
	u32 m = 0;

	if (attr & LEGACY_FASTRPC_ATTR_NOVA)
		m |= FASTRPC_ATTR_NOVA;
	if (attr & LEGACY_FASTRPC_ATTR_KEEP_MAP)
		m |= FASTRPC_ATTR_LEGACY_KEEP_MAP;
	return m;
}

static void legacy_sync_user(struct legacy_file *lf)
{
	struct fastrpc_user *fl = lf->fl;
	unsigned long flags;

	if (!fl)
		return;
	if (lf->notif_wake && !fl->exit_notif) {
		fl->exit_notif = true;
		spin_lock_irqsave(&fl->proc_state_notif.nqlock, flags);
		atomic_add(1, &fl->proc_state_notif.notif_queue_count);
		wake_up_interruptible(&fl->proc_state_notif.notif_wait_queue);
		spin_unlock_irqrestore(&fl->proc_state_notif.nqlock, flags);
	}
	fl->profile = lf->profile ? 1 : 0;
	fl->legacy_proc_flags = lf->proc_flags;
	if (lf->untrusted_process || fl->untrusted_process ||
	    current->tgid != lf->tgid_open) {
		lf->untrusted_process = true;
		fl->untrusted_process = true;
	}
	if (lf->multi_session_support)
		fl->multi_session_support = true;
	if (lf->sessionid)
		fl->sessionid = lf->sessionid;
	if (lf->sharedcb)
		fl->sharedcb = lf->sharedcb;
	if (lf->pd_type && fl->cctx->pd_type)
		fl->pd_type = lf->pd_type;
	fl->is_unsigned_pd = lf->unsigned_module;
	if (lf->user_cfg_valid) {
		fl->config.user_fd = lf->user_fd;
		fl->config.user_size = lf->user_size;
	}
}

static int legacy_ensure_user(struct legacy_file *lf, u32 domain)
{
	struct fastrpc_channel_ctx *cctx;
	struct fastrpc_user *fl;
	int err = 0;

	mutex_lock(&lf->lock);
	if (lf->fl)
		goto out;
	cctx = fastrpc_legacy_get_cctx(domain, lf->secure);
	if (IS_ERR(cctx)) {
		err = PTR_ERR(cctx);
		goto out;
	}
	fl = fastrpc_open_user(cctx, lf->secure);
	fastrpc_channel_ctx_put(cctx);
	if (IS_ERR(fl)) {
		err = PTR_ERR(fl);
		goto out;
	}
	lf->fl = fl;
	fl->is_legacy = true;
	legacy_sync_user(lf);
out:
	mutex_unlock(&lf->lock);
	return err;
}

static void legacy_drop_user(struct legacy_file *lf)
{
	struct fastrpc_user *fl = lf->fl;

	if (!fl)
		return;
	lf->fl = NULL;
	fastrpc_release_user(fl, lf->initialized);
}

static int legacy_get_info(struct legacy_file *lf, u32 *pdomain)
{
	struct fastrpc_pool_ctx *sctx;
	u32 domain = *pdomain;
	int err;

	mutex_lock(&lf->lock);
	if (lf->getinfo || lf->session_info_set) {
		mutex_unlock(&lf->lock);
		return -EBADR;
	}
	lf->getinfo = true;
	lf->session_info_set = true;
	mutex_unlock(&lf->lock);
	if (lf->fl)
		lf->fl->set_session_info = true;
	if (domain >= 7)
		return -ECHRNG;
	err = legacy_ensure_user(lf, domain);
	if (err)
		return err;
	lf->fl->set_session_info = true;
	legacy_sync_user(lf);
	if (lf->fl->untrusted_process)
		lf->untrusted_process = true;
	lf->cid = domain;
	lf->bound = true;
	sctx = fastrpc_session_alloc(lf->fl, false);
	if (!sctx)
		return -EUSERS;
	lf->fl->sctx = sctx;
	*pdomain = 1;
	return 0;
}

static int legacy_set_session_info(struct legacy_file *lf,
				   struct legacy_fastrpc_proc_sess_info *info)
{
	struct fastrpc_internal_sessinfo ss = {
		.domain_id = info->domain_id,
		.session_id = info->session_id,
		.pd = info->pd_type,
		.sharedcb = info->sharedcb,
	};
	struct fastrpc_user *fl;
	u32 domain;
	int err;

	if (lf->getinfo || lf->session_info_set)
		return -EBADR;
	if (current->tgid != lf->tgid_open)
		lf->untrusted_process = true;
	legacy_sync_user(lf);
	if (info->pd_type <= DEFAULT_UNUSED || info->pd_type >= MAX_PD_TYPE)
		return -EBADR;
	if (lf->untrusted_process && info->pd_type != USERPD)
		return -EBADR;
	lf->pd_type = info->pd_type;
	if (info->pd_type == SENSORS_STATICPD)
		lf->sharedcb = 1;
	if (info->session_id >= FASTRPC_MAX_SESSIONS_PER_PROCESS) {
		legacy_sync_user(lf);
		return -EBADR;
	}
	lf->sessionid = info->session_id;
	lf->multi_session_support = true;
	legacy_sync_user(lf);
	err = legacy_ensure_user(lf, info->domain_id);
	if (err) {
		lf->session_info_set = true;
		return err;
	}
	fl = lf->fl;
	legacy_sync_user(lf);
	err = fastrpc_set_session_info(fl, &ss);
	if (err)
		return err;
	lf->pd_type = fl->pd_type;
	lf->sharedcb = fl->sharedcb;
	lf->sessionid = fl->sessionid;
	lf->multi_session_support = true;
	lf->untrusted_process = fl->untrusted_process;
	domain = info->domain_id;
	err = legacy_get_info(lf, &domain);
	if (err)
		return err;
	info->domain_id = domain;
	return 0;
}

static int legacy_init(struct legacy_file *lf,
		       struct legacy_fastrpc_ioctl_init_attrs *uinit)
{
	struct legacy_fastrpc_ioctl_init *init = &uinit->init;
	struct fastrpc_user *fl;
	struct fastrpc_channel_ctx *cctx;
	bool unsigned_req;
	int err;

	if (init->filelen >= LEGACY_INIT_FILELEN_MAX ||
	    init->memlen >= LEGACY_INIT_MEMLEN_MAX)
		return -EFBIG;
	if (!lf->bound || lf->cid >= 7)
		return -ECHRNG;
	if (!lf->fl || !lf->fl->sctx)
		return -EBADR;
	if (lf->initialized) {
		if (init->flags == LEGACY_FASTRPC_INIT_CREATE)
			return -EALREADY;
		return -EBUSY;
	}
	fl = lf->fl;
	cctx = fl->cctx;
	unsigned_req = init->flags == LEGACY_FASTRPC_INIT_CREATE &&
		(uinit->attrs & FASTRPC_MODE_UNSIGNED_MODULE);
	if (!lf->secure && cctx->secure && cctx->unsigned_support &&
	    !fl->is_unsigned_pd)
		return -ECONNREFUSED;
	if (lf->sharedcb == 1 &&
	    init->flags != LEGACY_FASTRPC_INIT_ATTACH_SENSORS)
		return -EACCES;
	if (unsigned_req) {
		lf->unsigned_module = true;
		legacy_sync_user(lf);
	}
	if (lf->untrusted_process && init->flags == LEGACY_FASTRPC_INIT_CREATE &&
	    !lf->unsigned_module)
		return -ECONNREFUSED;
	lf->proc_flags = init->flags;
	legacy_sync_user(lf);

	switch (init->flags) {
	case LEGACY_FASTRPC_INIT_ATTACH:
	case LEGACY_FASTRPC_INIT_ATTACH_SENSORS:
		if (lf->dev_minor == 0)
			return -ECONNREFUSED;
		err = fastrpc_legacy_init_attach(fl,
			init->flags == LEGACY_FASTRPC_INIT_ATTACH_SENSORS);
		break;
	case LEGACY_FASTRPC_INIT_CREATE: {
		struct fastrpc_init_create ci = {
			.filelen = init->filelen,
			.filefd = init->filefd,
			.attrs = uinit->attrs,
			.siglen = uinit->siglen,
			.file = init->file,
		};

		if (init->mem || init->memfd)
			return -EINVAL;
		err = fastrpc_legacy_init_create(fl, &ci);
		break;
	}
	case LEGACY_FASTRPC_INIT_CREATE_STATIC: {
		struct fastrpc_init_create_static si = {
			.namelen = init->filelen,
			.memlen = init->memlen,
			.name = init->file,
		};

		if (lf->dev_minor == 0)
			return -ECONNREFUSED;
		err = fastrpc_legacy_init_create_static(fl, &si);
		if (err == -EACCES)
			err = -ECONNREFUSED;
		break;
	}
	default:
		err = -ENOTTY;
		break;
	}
	if (err)
		return err;
	lf->proc_flags = init->flags;
	lf->initialized = true;
	lf->pd_type = fl->pd_type;
	lf->sharedcb = fl->sharedcb;
	return 0;
}

static int legacy_invoke_args(struct legacy_file *lf, u32 handle, u32 sc,
			      u64 pra_u, void __user *fds_u,
			      void __user *attrs_u, u64 crc_u,
			      u64 pk_u, u64 pd_u, bool compat_remote)
{
	struct fastrpc_enhanced_invoke enhanced = { 0 };
	struct fastrpc_invoke_args *args = NULL;
	union legacy_remote_arg *pra = NULL;
	int *fds = NULL;
	u32 *attrs = NULL;
	u32 bufs, nbufs;
	int i, err;

	if (!lf->fl || !lf->bound || !lf->fl->sctx)
		return -EBADR;
	if (handle == LEGACY_FASTRPC_STATIC_HANDLE_PROCESS_GROUP ||
	    handle == LEGACY_FASTRPC_STATIC_HANDLE_DSP_UTILITIES)
		return -EINVAL;
	if (handle == LEGACY_FASTRPC_STATIC_HANDLE_CURRENT_PROCESS &&
	    ((sc >> 24) & 0x1f) == LEGACY_FASTRPC_STATIC_MID_ENABLE_NOTIF)
		lf->fl->init_notif = true;
	legacy_sync_user(lf);
	bufs = legacy_scalar_len(sc);
	nbufs = REMOTE_SCALARS_INBUFS(sc) + REMOTE_SCALARS_OUTBUFS(sc);
	if (bufs) {
		if (!pra_u)
			return -EFAULT;
		pra = kcalloc(bufs, sizeof(*pra), GFP_KERNEL);
		args = kcalloc(bufs, sizeof(*args), GFP_KERNEL);
		fds = kcalloc(bufs, sizeof(*fds), GFP_KERNEL);
		attrs = kcalloc(bufs, sizeof(*attrs), GFP_KERNEL);
		if (!pra || !args || !fds || !attrs) {
			err = -ENOMEM;
			goto out;
		}
		if (compat_remote) {
			union legacy_compat_remote_arg *cp;

			cp = memdup_user((void __user *)(uintptr_t)pra_u,
					 bufs * sizeof(*cp));
			if (IS_ERR(cp)) {
				err = PTR_ERR(cp);
				goto out;
			}
			for (i = 0; i < bufs; i++) {
				pra[i].buf.pv = (void *)(uintptr_t)cp[i].buf.pv;
				pra[i].buf.len = cp[i].buf.len;
			}
			kfree(cp);
		} else if (copy_from_user(pra,
				(void __user *)(uintptr_t)pra_u,
				bufs * sizeof(*pra))) {
			err = -EFAULT;
			goto out;
		}
		if (fds_u) {
			if (copy_from_user(fds, fds_u, bufs * sizeof(*fds))) {
				err = -EFAULT;
				goto out;
			}
		} else {
			for (i = 0; i < bufs; i++)
				fds[i] = -1;
		}
		if (attrs_u) {
			if (copy_from_user(attrs, attrs_u,
					   bufs * sizeof(*attrs))) {
				err = -EFAULT;
				goto out;
			}
		}
		for (i = 0; i < bufs; i++) {
			args[i].ptr = (u64)(uintptr_t)pra[i].buf.pv;
			args[i].length = pra[i].buf.len;
			args[i].fd = fds[i];
			args[i].attr = legacy_attr_to_modern(attrs[i]);
			if (i >= nbufs &&
			    (attrs[i] & LEGACY_FASTRPC_ATTR_NOMAP))
				args[i].attr |= FASTRPC_ATTR_NOMAP;
		}
	}
	enhanced.inv.handle = handle;
	enhanced.inv.sc = sc;
	enhanced.inv.args = (u64)(uintptr_t)args;
	enhanced.crc = crc_u;
	enhanced.perf_kernel = pk_u;
	enhanced.perf_dsp = pd_u;
	if (pk_u)
		lf->fl->profile = true;
	err = fastrpc_internal_invoke_ex(lf->fl, USER_MSG, &enhanced, args);
out:
	kfree(attrs);
	kfree(fds);
	kfree(args);
	kfree(pra);
	return err;
}

static int legacy_do_invoke(struct legacy_file *lf,
			    const struct legacy_fastrpc_ioctl_invoke *inv,
			    void __user *fds, void __user *attrs, u64 crc,
			    u64 pk, u64 pd, bool compat_remote)
{
	u64 pra = compat_remote ? (u64)(unsigned long)(inv->pra) : (u64)(uintptr_t)inv->pra;

	return legacy_invoke_args(lf, inv->handle, inv->sc, pra, fds, attrs,
				  crc, pk, pd, compat_remote);
}

static int legacy_mmap_do(struct legacy_file *lf, int fd, u32 flags,
			  u64 vaddrin, u64 size, u64 *vaddrout)
{
	struct fastrpc_req_mmap req = {
		.fd = fd,
		.flags = flags,
		.vaddrin = vaddrin,
		.size = size,
	};
	int err;

	if (!lf->initialized)
		return -EHOSTDOWN;
	if (!lf->fl || !lf->bound)
		return -EBADR;
	legacy_sync_user(lf);
	err = fastrpc_legacy_req_mmap_impl(lf->fl, &req, 0);
	if (!err)
		*vaddrout = req.vaddrout;
	return err;
}

static int legacy_munmap_do(struct legacy_file *lf, u64 vaddr, u64 size)
{
	struct fastrpc_req_munmap req = {
		.vaddrout = vaddr,
		.size = size,
	};

	if (!lf->initialized)
		return -EHOSTDOWN;
	if (!lf->fl || !lf->bound)
		return -EBADR;
	return fastrpc_legacy_req_munmap_impl(lf->fl, &req);
}

static int legacy_mmap_fd_do(struct legacy_file *lf, int fd, u32 flags,
			     u64 va, s64 len)
{
	if (!lf->initialized)
		return -EHOSTDOWN;
	if (!lf->fl || !lf->bound)
		return -EBADR;
	return fastrpc_legacy_munmap_fd(lf->fl, fd, va, (u64)len);
}

static int legacy_mem_map_do(struct legacy_file *lf,
			     struct legacy_fastrpc_mem_map *lm)
{
	struct fastrpc_mem_map req = { 0 };
	int err;

	if (!lf->initialized)
		return -EBADR;
	if (!lf->fl || !lf->bound)
		return -EBADR;
	req.version = 0;
	req.fd = lm->fd;
	req.offset = lm->offset;
	req.flags = lm->flags;
	req.vaddrin = lm->vaddrin;
	req.length = lm->length;
	req.attrs = legacy_attr_to_modern(lm->attrs);
	err = fastrpc_req_mem_map_impl(lf->fl, &req);
	if (!err)
		lm->vaddrout = req.vaddrout;
	return err;
}

static int legacy_mem_unmap_do(struct legacy_file *lf,
			       struct legacy_fastrpc_mem_unmap *lu)
{
	struct fastrpc_mem_unmap req = { 0 };
	int err;

	if (!lf->initialized)
		return -EBADR;
	if (!lf->fl || !lf->bound)
		return -EBADR;
	req.fd = lu->fd;
	req.vaddr = lu->vaddr;
	req.length = lu->length;
	err = fastrpc_legacy_req_mem_unmap_impl(lf->fl, &req);
	if (!err) {
		lu->fd = req.fd;
		lu->vaddr = req.vaddr;
		lu->length = req.length;
	}
	return err;
}

static int legacy_control_do(struct legacy_file *lf,
			     struct legacy_fastrpc_ioctl_control *cp)
{
	struct fastrpc_internal_control icp = { 0 };
	int err;

	if (cp->req == LEGACY_FASTRPC_CONTROL_KALLOC) {
		cp->kalloc.kalloc_support = 1;
		return 0;
	}
	if (cp->req == LEGACY_FASTRPC_CONTROL_ASYNC_WAKE)
		return 0;
	if (cp->req == LEGACY_FASTRPC_CONTROL_SMMU) {
		lf->sharedcb = cp->smmu.sharedcb;
		if (!lf->fl)
			return 0;
	}
	if (cp->req == LEGACY_FASTRPC_CONTROL_NOTIF_WAKE && !lf->fl) {
		lf->notif_wake = true;
		return 0;
	}
	if (cp->req == LEGACY_FASTRPC_CONTROL_RPC_POLL &&
	    (lf->cid != 3 ||
	     lf->proc_flags != LEGACY_FASTRPC_INIT_CREATE))
		return -EPERM;
	if (!lf->fl)
		return -EBADF;
	icp.req = cp->req;
	memcpy(&icp.lp, &cp->lp, sizeof(cp->lp));
	err = fastrpc_internal_control(lf->fl, &icp);
	if (!err && cp->req == LEGACY_FASTRPC_CONTROL_SMMU)
		lf->sharedcb = lf->fl->sharedcb;
	return err;
}

static int legacy_dsp_info_do(struct legacy_file *lf,
			      struct legacy_fastrpc_ioctl_capability *cap)
{
	static const u32 kcap[] = { 2, 1, 1, 1 };
	struct fastrpc_ioctl_capability mc = { 0 };
	int err;

	if (cap->domain >= 7)
		return -ECHRNG;
	if (cap->attribute_id >= 260)
		return -EOVERFLOW;
	cap->capability = 0;
	if (cap->attribute_id >= LEGACY_FASTRPC_MAX_DSP_ATTRIBUTES) {
		u32 idx = cap->attribute_id - LEGACY_FASTRPC_MAX_DSP_ATTRIBUTES;

		if (idx < ARRAY_SIZE(kcap))
			cap->capability = kcap[idx];
		return 0;
	}
	if (cap->domain == MDSP_DOMAIN_ID)
		return 0;
	if (!lf->fl || !lf->fl->sctx)
		return -EBADR;
	mc.domain = cap->domain;
	mc.attribute_id = cap->attribute_id;
	err = fastrpc_get_dsp_info_impl(lf->fl, &mc);
	if (err)
		return err;
	cap->capability = mc.capability;
	return 0;
}

static int legacy_invoke2_do(struct legacy_file *lf,
			     struct legacy_fastrpc_ioctl_invoke2 *i2,
			     bool compat_remote)
{
	u64 param = compat_remote ? (u64)(unsigned long)(compat_uptr_t)i2->invparam :
		(u64)i2->invparam;
	void __user *up = (void __user *)(uintptr_t)param;
	u32 size = i2->size;
	int err;

	switch (i2->req) {
	case LEGACY_FASTRPC_INVOKE2_ASYNC:
	case LEGACY_FASTRPC_INVOKE2_ASYNC_RESPONSE:
		if (!lf->fl || lf->cid != 3 || !lf->fl->sctx)
			return -EBADR;
		return -EPROTONOSUPPORT;
	case LEGACY_FASTRPC_INVOKE2_KERNEL_OPTIMIZATIONS: {
		u32 concurrency;

		if (size != sizeof(u32))
			return -EBADE;
		if (copy_from_user(&concurrency, up, sizeof(concurrency)))
			return -EFAULT;
		if (!lf->fl || !lf->fl->sctx)
			return -EBADR;
		return fastrpc_legacy_create_persistent_headers(lf->fl,
							 concurrency);
	}
	case LEGACY_FASTRPC_INVOKE2_STATUS_NOTIF:
		if (size > sizeof(struct legacy_fastrpc_ioctl_notif_rsp))
			return -EBADE;
		if (!lf->fl)
			return -EBADR;
		lf->fl->init_notif = true;
		return fastrpc_get_notif_response(NULL, up, lf->fl);
	case LEGACY_FASTRPC_INVOKE2_PROC_SHAREDBUF_INFO: {
		struct legacy_fastrpc_proc_sharedbuf_info bi = { 0 };

		if (size > sizeof(bi))
			return -EBADE;
		if (size && copy_from_user(&bi, up, size))
			return -EFAULT;
		lf->user_fd = bi.buf_fd;
		lf->user_size = bi.buf_size;
		lf->user_cfg_valid = true;
		legacy_sync_user(lf);
		return 0;
	}
	case LEGACY_FASTRPC_INVOKE2_SESS_INFO: {
		struct legacy_fastrpc_proc_sess_info si = { 0 };

		if (size > sizeof(si))
			return -EBADE;
		if (size && copy_from_user(&si, up, size))
			return -EFAULT;
		err = legacy_set_session_info(lf, &si);
		if (err)
			return err;
		if (copy_to_user(up, &si, sizeof(si)))
			return -EFAULT;
		return 0;
	}
	default:
		return -ENOTTY;
	}
}

static int legacy_dspsignal_do(struct legacy_file *lf, u32 req, u32 sid,
			       u32 arg)
{
	struct fastrpc_internal_dspsignal fs = {
		.req = req,
		.signal_id = sid,
		.flags = arg,
	};

	if (sid >= FASTRPC_DSPSIGNAL_NUM_SIGNALS)
		return req == LEGACY_DSPSIGNAL_SIGNAL ? -EBADR : -EINVAL;
	if (!lf->fl || !lf->bound || lf->cid >= 7 || !lf->fl->sctx)
		return -EBADR;
	if (req == LEGACY_DSPSIGNAL_WAIT)
		fs.timeout_usec = arg;
	return fastrpc_invoke_dspsignal(lf->fl, &fs);
}

static int legacy_notif_do(struct legacy_file *lf, void __user *up)
{
	if (!lf->fl)
		return -EBADF;
	lf->fl->init_notif = true;
	return fastrpc_get_notif_response(NULL, up, lf->fl);
}

static long legacy_native_ioctl(struct legacy_file *lf, unsigned int cmd,
				unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	int err;

	switch (cmd) {
	case LEGACY_FASTRPC_IOCTL_INVOKE: {
		struct legacy_fastrpc_ioctl_invoke p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_do_invoke(lf, &p, NULL, NULL, 0, 0, 0, false);
	}
	case LEGACY_FASTRPC_IOCTL_INVOKE_FD: {
		struct legacy_fastrpc_ioctl_invoke_fd p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_do_invoke(lf, &p.inv, p.fds, NULL, 0, 0, 0, false);
	}
	case LEGACY_FASTRPC_IOCTL_INVOKE_ATTRS: {
		struct legacy_fastrpc_ioctl_invoke_attrs p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_do_invoke(lf, &p.inv, p.fds, p.attrs, 0, 0, 0, false);
	}
	case LEGACY_FASTRPC_IOCTL_INVOKE_CRC: {
		struct legacy_fastrpc_ioctl_invoke_crc p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_do_invoke(lf, &p.inv, p.fds, p.attrs,
					(u64)(uintptr_t)p.crc, 0, 0, false);
	}
	case LEGACY_FASTRPC_IOCTL_INVOKE_PERF: {
		struct legacy_fastrpc_ioctl_invoke_perf p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_do_invoke(lf, &p.inv, p.fds, p.attrs,
					(u64)(uintptr_t)p.crc,
					(u64)(uintptr_t)p.perf_kernel,
					(u64)(uintptr_t)p.perf_dsp, false);
	}
	case LEGACY_FASTRPC_IOCTL_SETMODE: {
		u32 mode = (u32)arg;

		if (mode == LEGACY_FASTRPC_MODE_PARALLEL ||
		    mode == LEGACY_FASTRPC_MODE_SERIAL) {
			lf->mode = mode;
			return 0;
		}
		if (mode == LEGACY_FASTRPC_MODE_PROFILE) {
			lf->profile = mode;
			if (lf->fl)
				lf->fl->profile = 1;
			return 0;
		}
		if (mode == LEGACY_FASTRPC_MODE_SESSION) {
			if (lf->untrusted_process)
				return -EPERM;
			if (!lf->multi_session_support)
				lf->sessionid = 1;
			return 0;
		}
		return -ENOTTY;
	}
	case LEGACY_FASTRPC_IOCTL_GETINFO: {
		u32 info;

		if (copy_from_user(&info, uarg, sizeof(info)))
			return -EFAULT;
		err = legacy_get_info(lf, &info);
		if (err)
			return err;
		if (copy_to_user(uarg, &info, sizeof(info)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_FASTRPC_IOCTL_INIT:
	case LEGACY_FASTRPC_IOCTL_INIT_ATTRS: {
		struct legacy_fastrpc_ioctl_init_attrs p = { 0 };
		size_t len = cmd == LEGACY_FASTRPC_IOCTL_INIT ?
			sizeof(p.init) : sizeof(p);

		if (copy_from_user(&p, uarg, len))
			return -EFAULT;
		return legacy_init(lf, &p);
	}
	case LEGACY_FASTRPC_IOCTL_MMAP: {
		struct legacy_fastrpc_ioctl_mmap p;
		u64 out = 0;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_mmap_do(lf, p.fd, p.flags, p.vaddrin, p.size, &out);
		if (err)
			return err;
		p.vaddrout = out;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_FASTRPC_IOCTL_MMAP_64: {
		struct legacy_fastrpc_ioctl_mmap_64 p;
		u64 out = 0;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_mmap_do(lf, p.fd, p.flags, p.vaddrin, p.size, &out);
		if (err)
			return err;
		p.vaddrout = out;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_FASTRPC_IOCTL_MUNMAP: {
		struct legacy_fastrpc_ioctl_munmap p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_munmap_do(lf, p.vaddrout, p.size);
	}
	case LEGACY_FASTRPC_IOCTL_MUNMAP_64: {
		struct legacy_fastrpc_ioctl_munmap_64 p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_munmap_do(lf, p.vaddrout, p.size);
	}
	case LEGACY_FASTRPC_IOCTL_MUNMAP_FD: {
		struct legacy_fastrpc_ioctl_munmap_fd p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_mmap_fd_do(lf, p.fd, p.flags, p.va, p.len);
	}
	case LEGACY_FASTRPC_IOCTL_MEM_MAP: {
		struct legacy_fastrpc_ioctl_mem_map p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_mem_map_do(lf, &p.m);
		if (err)
			return err;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_FASTRPC_IOCTL_MEM_UNMAP: {
		struct legacy_fastrpc_ioctl_mem_unmap p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_mem_unmap_do(lf, &p.um);
		if (err)
			return err;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_FASTRPC_IOCTL_CONTROL: {
		struct legacy_fastrpc_ioctl_control p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_control_do(lf, &p);
		if (err)
			return err;
		if (p.req == LEGACY_FASTRPC_CONTROL_KALLOC &&
		    copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_FASTRPC_IOCTL_GET_DSP_INFO: {
		struct legacy_fastrpc_ioctl_capability p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_dsp_info_do(lf, &p);
		if (err)
			return err;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_FASTRPC_IOCTL_INVOKE2: {
		struct legacy_fastrpc_ioctl_invoke2 p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_invoke2_do(lf, &p, false);
	}
	case LEGACY_FASTRPC_IOCTL_NOTIF_RSP:
		return legacy_notif_do(lf, uarg);
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CREATE:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_DESTROY:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_SIGNAL:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_WAIT:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CANCEL_WAIT: {
		u32 sid = 0, extra = 0;
		u32 req;

		if (copy_from_user(&sid, uarg, sizeof(sid)))
			return -EFAULT;
		if (cmd == LEGACY_FASTRPC_IOCTL_DSPSIGNAL_WAIT &&
		    copy_from_user(&extra, (char __user *)uarg + 4, 4))
			return -EFAULT;
		if (cmd == LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CREATE)
			req = LEGACY_DSPSIGNAL_CREATE;
		else if (cmd == LEGACY_FASTRPC_IOCTL_DSPSIGNAL_DESTROY)
			req = LEGACY_DSPSIGNAL_DESTROY;
		else if (cmd == LEGACY_FASTRPC_IOCTL_DSPSIGNAL_SIGNAL)
			req = LEGACY_DSPSIGNAL_SIGNAL;
		else if (cmd == LEGACY_FASTRPC_IOCTL_DSPSIGNAL_WAIT)
			req = LEGACY_DSPSIGNAL_WAIT;
		else
			req = LEGACY_DSPSIGNAL_CANCEL_WAIT;
		if (cmd == LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CREATE &&
		    copy_from_user(&extra, (char __user *)uarg + 4, 4))
			return -EFAULT;
		return legacy_dspsignal_do(lf, req, sid, extra);
	}
	default:
		return -ENOTTY;
	}
}

#ifdef CONFIG_COMPAT
static long legacy_compat_ioctl(struct legacy_file *lf, unsigned int cmd,
				unsigned long arg)
{
	void __user *uarg = compat_ptr(arg);
	int err;

	switch (cmd) {
	case LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE: {
		struct legacy_compat_fastrpc_ioctl_invoke p;
		struct legacy_fastrpc_ioctl_invoke ni;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		ni.handle = p.handle;
		ni.sc = p.sc;
		ni.pra = (void *)(uintptr_t)p.pra;
		return legacy_do_invoke(lf, &ni, NULL, NULL, 0, 0, 0, true);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_FD: {
		struct legacy_compat_fastrpc_ioctl_invoke_fd p;
		struct legacy_fastrpc_ioctl_invoke ni;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		ni.handle = p.inv.handle;
		ni.sc = p.inv.sc;
		ni.pra = (void *)(uintptr_t)p.inv.pra;
		return legacy_do_invoke(lf, &ni, compat_ptr(p.fds), NULL, 0, 0, 0, true);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_ATTRS: {
		struct legacy_compat_fastrpc_ioctl_invoke_attrs p;
		struct legacy_fastrpc_ioctl_invoke ni;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		ni.handle = p.inv.handle;
		ni.sc = p.inv.sc;
		ni.pra = (void *)(uintptr_t)p.inv.pra;
		return legacy_do_invoke(lf, &ni, compat_ptr(p.fds),
					compat_ptr(p.attrs), 0, 0, 0, true);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_CRC: {
		struct legacy_compat_fastrpc_ioctl_invoke_crc p;
		struct legacy_fastrpc_ioctl_invoke ni;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		ni.handle = p.inv.handle;
		ni.sc = p.inv.sc;
		ni.pra = (void *)(uintptr_t)p.inv.pra;
		return legacy_do_invoke(lf, &ni, compat_ptr(p.fds),
					compat_ptr(p.attrs),
					(u64)(uintptr_t)compat_ptr(p.crc),
					0, 0, true);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_PERF: {
		struct legacy_compat_fastrpc_ioctl_invoke_perf p;
		struct legacy_fastrpc_ioctl_invoke ni;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		ni.handle = p.inv.handle;
		ni.sc = p.inv.sc;
		ni.pra = (void *)(uintptr_t)p.inv.pra;
		return legacy_do_invoke(lf, &ni, compat_ptr(p.fds),
					compat_ptr(p.attrs),
					(u64)(uintptr_t)compat_ptr(p.crc),
					(u64)(uintptr_t)compat_ptr(p.perf_kernel),
					(u64)(uintptr_t)compat_ptr(p.perf_dsp), true);
	}
	case LEGACY_FASTRPC_IOCTL_SETMODE:
		return legacy_native_ioctl(lf, cmd, arg);
	case LEGACY_FASTRPC_IOCTL_GETINFO: {
		u32 info;

		if (copy_from_user(&info, uarg, sizeof(info)))
			return -EFAULT;
		err = legacy_get_info(lf, &info);
		if (err)
			return err;
		if (copy_to_user(uarg, &info, sizeof(info)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_INIT:
	case LEGACY_COMPAT_FASTRPC_IOCTL_INIT_ATTRS: {
		struct legacy_fastrpc_ioctl_init_attrs ni = { 0 };
		size_t len;

		if (cmd == LEGACY_COMPAT_FASTRPC_IOCTL_INIT) {
			struct legacy_compat_fastrpc_ioctl_init p;

			len = sizeof(p);
			if (copy_from_user(&p, uarg, len))
				return -EFAULT;
			ni.init.flags = p.flags;
			ni.init.file = (uintptr_t)compat_ptr(p.file);
			ni.init.filelen = (u32)p.filelen;
			ni.init.filefd = p.filefd;
			ni.init.mem = (uintptr_t)compat_ptr(p.mem);
			ni.init.memlen = (u32)p.memlen;
			ni.init.memfd = p.memfd;
		} else {
			struct legacy_compat_fastrpc_ioctl_init_attrs p;

			if (copy_from_user(&p, uarg, sizeof(p)))
				return -EFAULT;
			ni.init.flags = p.init.flags;
			ni.init.file = (uintptr_t)compat_ptr(p.init.file);
			ni.init.filelen = (u32)p.init.filelen;
			ni.init.filefd = p.init.filefd;
			ni.init.mem = (uintptr_t)compat_ptr(p.init.mem);
			ni.init.memlen = (u32)p.init.memlen;
			ni.init.memfd = p.init.memfd;
			ni.attrs = p.attrs;
			ni.siglen = p.siglen;
		}
		return legacy_init(lf, &ni);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_GET_DSP_INFO: {
		struct legacy_compat_fastrpc_ioctl_capability p;
		struct legacy_fastrpc_ioctl_capability ni;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		ni.domain = p.domain;
		ni.attribute_id = p.attribute_id;
		ni.capability = p.capability;
		err = legacy_dsp_info_do(lf, &ni);
		if (err)
			return err;
		p.capability = ni.capability;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_MMAP: {
		struct legacy_compat_fastrpc_ioctl_mmap p;
		u64 out = 0;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_mmap_do(lf, p.fd, p.flags, p.vaddrin, p.size, &out);
		if (err)
			return err;
		p.vaddrout = (compat_uptr_t)out;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_MMAP_64: {
		struct legacy_compat_fastrpc_ioctl_mmap_64 p;
		u64 out = 0;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		err = legacy_mmap_do(lf, p.fd, p.flags, p.vaddrin, p.size, &out);
		if (err)
			return err;
		p.vaddrout = out;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_MUNMAP: {
		struct legacy_compat_fastrpc_ioctl_munmap p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_munmap_do(lf, p.vaddrout, p.size);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_MUNMAP_64: {
		struct legacy_compat_fastrpc_ioctl_munmap_64 p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_munmap_do(lf, p.vaddrout, p.size);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_MUNMAP_FD: {
		struct legacy_compat_fastrpc_ioctl_munmap_fd p;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		return legacy_mmap_fd_do(lf, p.fd, p.flags, p.va, p.len);
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_MEM_MAP: {
		struct legacy_compat_fastrpc_ioctl_mem_map p;
		struct legacy_fastrpc_mem_map nm;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		if (p.version != 0)
			return -EINVAL;
		nm.fd = p.m.fd;
		nm.offset = p.m.offset;
		nm.flags = p.m.flags;
		nm.attrs = p.m.attrs;
		nm.vaddrin = p.m.vaddrin;
		nm.length = p.m.length;
		nm.vaddrout = p.m.vaddrout;
		err = legacy_mem_map_do(lf, &nm);
		if (err)
			return err;
		p.m.vaddrout = nm.vaddrout;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_MEM_UNMAP: {
		struct legacy_compat_fastrpc_ioctl_mem_unmap p;
		struct legacy_fastrpc_mem_unmap nm;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		if (p.version != 0)
			return -EINVAL;
		nm.fd = p.um.fd;
		nm.vaddr = p.um.vaddr;
		nm.length = p.um.length;
		err = legacy_mem_unmap_do(lf, &nm);
		if (err)
			return err;
		p.um.fd = nm.fd;
		p.um.vaddr = nm.vaddr;
		p.um.length = nm.length;
		if (copy_to_user(uarg, &p, sizeof(p)))
			return -EFAULT;
		return 0;
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_CONTROL: {
		struct legacy_compat_fastrpc_ioctl_control p;
		struct legacy_fastrpc_ioctl_control np = { 0 };

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		np.req = p.req;
		memcpy(&np.lp, &p.lp, sizeof(p.lp));
		err = legacy_control_do(lf, &np);
		if (err)
			return err;
		if (p.req == LEGACY_FASTRPC_CONTROL_KALLOC) {
			p.kalloc.kalloc_support = np.kalloc.kalloc_support;
			if (copy_to_user(uarg, &p, sizeof(p)))
				return -EFAULT;
		}
		return 0;
	}
	case LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE2: {
		struct legacy_compat_fastrpc_ioctl_invoke2 p;
		struct legacy_fastrpc_ioctl_invoke2 ni;

		if (copy_from_user(&p, uarg, sizeof(p)))
			return -EFAULT;
		ni.req = p.req;
		ni.invparam = p.invparam;
		ni.size = p.size;
		ni.err = p.err;
		return legacy_invoke2_do(lf, &ni, true);
	}
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CREATE:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_DESTROY:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_SIGNAL:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_WAIT:
	case LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CANCEL_WAIT:
		return legacy_native_ioctl(lf, cmd, arg);
	default:
		return -ENOTTY;
	}
}
#endif

static long legacy_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct legacy_file *lf = file->private_data;

#ifdef CONFIG_COMPAT
	if (in_compat_syscall())
		return legacy_compat_ioctl(lf, cmd, arg);
#endif
	return legacy_native_ioctl(lf, cmd, arg);
}

#ifdef CONFIG_COMPAT
static long legacy_compat_device_ioctl(struct file *file, unsigned int cmd,
				       unsigned long arg)
{
	struct legacy_file *lf = file->private_data;

	return legacy_compat_ioctl(lf, cmd, arg);
}
#endif

static int legacy_open(struct inode *inode, struct file *file)
{
	struct legacy_misc *lm = container_of(file->private_data,
					     struct legacy_misc, misc);
	struct legacy_file *lf;

	lf = kzalloc(sizeof(*lf), GFP_KERNEL);
	if (!lf)
		return -ENOMEM;
	mutex_init(&lf->lock);
	lf->secure = lm->secure;
	lf->dev_minor = lm->secure ? 1 : 0;
	lf->tgid_open = current->tgid;
	lf->mode = LEGACY_FASTRPC_MODE_SERIAL;
	lf->sessionid = 0;
	file->private_data = lf;
	return 0;
}

static int legacy_release(struct inode *inode, struct file *file)
{
	struct legacy_file *lf = file->private_data;

	if (!lf)
		return 0;
	mutex_lock(&lf->lock);
	legacy_drop_user(lf);
	mutex_unlock(&lf->lock);
	mutex_destroy(&lf->lock);
	kfree(lf);
	file->private_data = NULL;
	return 0;
}

static const struct file_operations legacy_fops = {
	.owner = THIS_MODULE,
	.open = legacy_open,
	.release = legacy_release,
	.unlocked_ioctl = legacy_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = legacy_compat_device_ioctl,
#endif
};

int fastrpc_legacy_init(void)
{
	int i, err;

	for (i = 0; i < 2; i++) {
		struct legacy_misc *lm = &legacy_devs[i];

		memset(lm, 0, sizeof(*lm));
		lm->secure = i == 1;
		lm->misc.minor = MISC_DYNAMIC_MINOR;
		lm->misc.name = lm->secure ? LEGACY_DEVICE_NAME_SECURE :
					     LEGACY_DEVICE_NAME;
		lm->misc.fops = &legacy_fops;
		err = misc_register(&lm->misc);
		if (err)
			goto err;
	}
	return 0;
err:
	while (--i >= 0)
		misc_deregister(&legacy_devs[i].misc);
	return err;
}

void fastrpc_legacy_exit(void)
{
	int i;

	for (i = 1; i >= 0; i--)
		misc_deregister(&legacy_devs[i].misc);
}
