/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FASTRPC_LEGACY_ABI_H
#define FASTRPC_LEGACY_ABI_H

#include <linux/types.h>
#include <linux/ioctl.h>
#include <linux/compat.h>

#define LEGACY_FASTRPC_MODE_PARALLEL	0
#define LEGACY_FASTRPC_MODE_SERIAL	1
#define LEGACY_FASTRPC_MODE_PROFILE	2
#define LEGACY_FASTRPC_MODE_SESSION	4

#define LEGACY_FASTRPC_ATTR_NOVA		0x1
#define LEGACY_FASTRPC_ATTR_NON_COHERENT	0x2
#define LEGACY_FASTRPC_ATTR_COHERENT		0x4
#define LEGACY_FASTRPC_ATTR_KEEP_MAP		0x8
#define LEGACY_FASTRPC_ATTR_NOMAP		0x10
#define LEGACY_FASTRPC_ATTR_FORCE_NOFLUSH	0x20
#define LEGACY_FASTRPC_ATTR_FORCE_NOINVALIDATE	0x40

#define LEGACY_FASTRPC_INIT_ATTACH		0
#define LEGACY_FASTRPC_INIT_CREATE		1
#define LEGACY_FASTRPC_INIT_CREATE_STATIC	2
#define LEGACY_FASTRPC_INIT_ATTACH_SENSORS	3
#define LEGACY_FASTRPC_INIT_NO_CREATE		(-1)

#define LEGACY_FASTRPC_INVOKE2_ASYNC			1
#define LEGACY_FASTRPC_INVOKE2_ASYNC_RESPONSE		2
#define LEGACY_FASTRPC_INVOKE2_KERNEL_OPTIMIZATIONS	3
#define LEGACY_FASTRPC_INVOKE2_STATUS_NOTIF		4
#define LEGACY_FASTRPC_INVOKE2_PROC_SHAREDBUF_INFO	5
#define LEGACY_FASTRPC_INVOKE2_SESS_INFO		6

#define LEGACY_FASTRPC_MAP_STATIC		0
#define LEGACY_FASTRPC_MAP_FD			2
#define LEGACY_FASTRPC_MAP_FD_DELAYED		3
#define LEGACY_FASTRPC_MAP_FD_NOMAP		16

#define LEGACY_ADSP_MMAP_HEAP_ADDR		4
#define LEGACY_ADSP_MMAP_DMA_BUFFER		6
#define LEGACY_ADSP_MMAP_REMOTE_HEAP_ADDR	8
#define LEGACY_ADSP_MMAP_ADD_PAGES		0x1000
#define LEGACY_ADSP_MMAP_ADD_PAGES_LLC		0x3000
#define LEGACY_ADSP_MMAP_PERSIST_HDR		0x4000

#define LEGACY_FASTRPC_CONTROL_LATENCY		1
#define LEGACY_FASTRPC_CONTROL_SMMU		2
#define LEGACY_FASTRPC_CONTROL_KALLOC		3
#define LEGACY_FASTRPC_CONTROL_WAKELOCK		4
#define LEGACY_FASTRPC_CONTROL_PM		5
#define LEGACY_FASTRPC_CONTROL_DSPPROCESS_CLEAN	6
#define LEGACY_FASTRPC_CONTROL_RPC_POLL		7
#define LEGACY_FASTRPC_CONTROL_ASYNC_WAKE	8
#define LEGACY_FASTRPC_CONTROL_NOTIF_WAKE	9

#define LEGACY_DSPSIGNAL_SIGNAL		1
#define LEGACY_DSPSIGNAL_WAIT		2
#define LEGACY_DSPSIGNAL_CREATE		3
#define LEGACY_DSPSIGNAL_DESTROY	4
#define LEGACY_DSPSIGNAL_CANCEL_WAIT	5

#define LEGACY_INIT_FILELEN_MAX		(2 * 1024 * 1024)
#define LEGACY_INIT_MEMLEN_MAX		(8 * 1024 * 1024)
#define LEGACY_MAX_PERSISTENT_HEADERS	25
#define LEGACY_FASTRPC_MAX_ATTRIBUTES	260
#define LEGACY_FASTRPC_MAX_DSP_ATTRIBUTES 256
#define LEGACY_ASYNC_FASTRPC_CAP	9

#define LEGACY_FASTRPC_STATIC_HANDLE_PROCESS_GROUP	1
#define LEGACY_FASTRPC_STATIC_HANDLE_DSP_UTILITIES	2
#define LEGACY_FASTRPC_STATIC_HANDLE_CURRENT_PROCESS	4
#define LEGACY_FASTRPC_STATIC_HANDLE_MAX		20
#define LEGACY_FASTRPC_STATIC_MID_ENABLE_NOTIF		10

#define LEGACY_DEVICE_NAME		"adsprpc-smd"
#define LEGACY_DEVICE_NAME_SECURE	"adsprpc-smd-secure"

struct legacy_remote_buf {
	void *pv;
	size_t len;
};

struct legacy_remote_dma_handle {
	int fd;
	uint32_t offset;
};

union legacy_remote_arg {
	struct legacy_remote_buf buf;
	struct legacy_remote_dma_handle dma;
	uint32_t h;
};

struct legacy_fastrpc_ioctl_invoke {
	uint32_t handle;
	uint32_t sc;
	union legacy_remote_arg *pra;
};

struct legacy_fastrpc_ioctl_invoke_fd {
	struct legacy_fastrpc_ioctl_invoke inv;
	int *fds;
};

struct legacy_fastrpc_ioctl_invoke_attrs {
	struct legacy_fastrpc_ioctl_invoke inv;
	int *fds;
	unsigned int *attrs;
};

struct legacy_fastrpc_ioctl_invoke_crc {
	struct legacy_fastrpc_ioctl_invoke inv;
	int *fds;
	unsigned int *attrs;
	unsigned int *crc;
};

struct legacy_fastrpc_ioctl_invoke_perf {
	struct legacy_fastrpc_ioctl_invoke inv;
	int *fds;
	unsigned int *attrs;
	unsigned int *crc;
	uint64_t *perf_kernel;
	uint64_t *perf_dsp;
};

struct legacy_fastrpc_async_job {
	uint32_t isasyncjob;
	uint64_t jobid;
	uint32_t reserved;
};

struct legacy_fastrpc_ioctl_invoke_async {
	struct legacy_fastrpc_ioctl_invoke inv;
	int *fds;
	unsigned int *attrs;
	unsigned int *crc;
	uint64_t *perf_kernel;
	uint64_t *perf_dsp;
	struct legacy_fastrpc_async_job *job;
};

struct legacy_fastrpc_ioctl_invoke_async_no_perf {
	struct legacy_fastrpc_ioctl_invoke inv;
	int *fds;
	unsigned int *attrs;
	unsigned int *crc;
	struct legacy_fastrpc_async_job *job;
};

struct legacy_fastrpc_ioctl_async_response {
	uint64_t jobid;
	int result;
	uint64_t *perf_kernel;
	uint64_t *perf_dsp;
	uint32_t handle;
	uint32_t sc;
};

struct legacy_fastrpc_ioctl_notif_rsp {
	int domain;
	int session;
	uint32_t status;
};

struct legacy_fastrpc_proc_sharedbuf_info {
	int buf_fd;
	int buf_size;
};

struct legacy_fastrpc_proc_sess_info {
	uint32_t domain_id;
	uint32_t session_id;
	uint32_t pd_type;
	uint32_t sharedcb;
};

struct legacy_fastrpc_ioctl_invoke2 {
	uint32_t req;
	uintptr_t invparam;
	uint32_t size;
	int err;
};

struct legacy_fastrpc_ioctl_init {
	uint32_t flags;
	uintptr_t file;
	uint32_t filelen;
	int32_t filefd;
	uintptr_t mem;
	uint32_t memlen;
	int32_t memfd;
};

struct legacy_fastrpc_ioctl_init_attrs {
	struct legacy_fastrpc_ioctl_init init;
	int attrs;
	unsigned int siglen;
};

struct legacy_fastrpc_ioctl_mmap {
	int fd;
	uint32_t flags;
	uintptr_t vaddrin;
	size_t size;
	uintptr_t vaddrout;
};

struct legacy_fastrpc_ioctl_mmap_64 {
	int fd;
	uint32_t flags;
	uint64_t vaddrin;
	size_t size;
	uint64_t vaddrout;
};

struct legacy_fastrpc_ioctl_munmap {
	uintptr_t vaddrout;
	size_t size;
};

struct legacy_fastrpc_ioctl_munmap_64 {
	uint64_t vaddrout;
	size_t size;
};

struct legacy_fastrpc_ioctl_munmap_fd {
	int fd;
	uint32_t flags;
	uintptr_t va;
	ssize_t len;
};

struct legacy_fastrpc_mem_map {
	int fd;
	int offset;
	uint32_t flags;
	int attrs;
	uintptr_t vaddrin;
	size_t length;
	uint64_t vaddrout;
};

struct legacy_fastrpc_ioctl_mem_map {
	int version;
	union {
		struct legacy_fastrpc_mem_map m;
		int reserved[14];
	};
};

struct legacy_fastrpc_mem_unmap {
	int fd;
	uint64_t vaddr;
	size_t length;
};

struct legacy_fastrpc_ioctl_mem_unmap {
	int version;
	union {
		struct legacy_fastrpc_mem_unmap um;
		int reserved[10];
	};
};

struct legacy_fastrpc_ioctl_control {
	uint32_t req;
	union {
		struct {
			uint32_t enable;
			uint32_t latency;
		} lp;
		struct {
			uint32_t kalloc_support;
		} kalloc;
		struct {
			uint32_t enable;
		} wp;
		struct {
			uint32_t timeout;
		} pm;
		struct {
			uint32_t sharedcb;
		} smmu;
	};
};

struct legacy_fastrpc_ioctl_capability {
	uint32_t domain;
	uint32_t attribute_id;
	uint32_t capability;
};

struct legacy_fastrpc_ioctl_dspsignal_create {
	uint32_t signal_id;
	uint32_t flags;
};

struct legacy_fastrpc_ioctl_dspsignal_destroy {
	uint32_t signal_id;
};

struct legacy_fastrpc_ioctl_dspsignal_signal {
	uint32_t signal_id;
};

struct legacy_fastrpc_ioctl_dspsignal_wait {
	uint32_t signal_id;
	uint32_t timeout_usec;
};

struct legacy_fastrpc_ioctl_dspsignal_cancel_wait {
	uint32_t signal_id;
};

#define LEGACY_FASTRPC_IOCTL_INVOKE \
	_IOWR('R', 1, struct legacy_fastrpc_ioctl_invoke)
#define LEGACY_FASTRPC_IOCTL_MMAP \
	_IOWR('R', 2, struct legacy_fastrpc_ioctl_mmap)
#define LEGACY_FASTRPC_IOCTL_MUNMAP \
	_IOWR('R', 3, struct legacy_fastrpc_ioctl_munmap)
#define LEGACY_FASTRPC_IOCTL_INVOKE_FD \
	_IOWR('R', 4, struct legacy_fastrpc_ioctl_invoke_fd)
#define LEGACY_FASTRPC_IOCTL_SETMODE _IOWR('R', 5, uint32_t)
#define LEGACY_FASTRPC_IOCTL_INIT \
	_IOWR('R', 6, struct legacy_fastrpc_ioctl_init)
#define LEGACY_FASTRPC_IOCTL_INVOKE_ATTRS \
	_IOWR('R', 7, struct legacy_fastrpc_ioctl_invoke_attrs)
#define LEGACY_FASTRPC_IOCTL_GETINFO _IOWR('R', 8, uint32_t)
#define LEGACY_FASTRPC_IOCTL_INIT_ATTRS \
	_IOWR('R', 10, struct legacy_fastrpc_ioctl_init_attrs)
#define LEGACY_FASTRPC_IOCTL_INVOKE_CRC \
	_IOWR('R', 11, struct legacy_fastrpc_ioctl_invoke_crc)
#define LEGACY_FASTRPC_IOCTL_CONTROL \
	_IOWR('R', 12, struct legacy_fastrpc_ioctl_control)
#define LEGACY_FASTRPC_IOCTL_MUNMAP_FD \
	_IOWR('R', 13, struct legacy_fastrpc_ioctl_munmap_fd)
#define LEGACY_FASTRPC_IOCTL_MMAP_64 \
	_IOWR('R', 14, struct legacy_fastrpc_ioctl_mmap_64)
#define LEGACY_FASTRPC_IOCTL_MUNMAP_64 \
	_IOWR('R', 15, struct legacy_fastrpc_ioctl_munmap_64)
#define LEGACY_FASTRPC_IOCTL_GET_DSP_INFO \
	_IOWR('R', 17, struct legacy_fastrpc_ioctl_capability)
#define LEGACY_FASTRPC_IOCTL_INVOKE2 \
	_IOWR('R', 18, struct legacy_fastrpc_ioctl_invoke2)
#define LEGACY_FASTRPC_IOCTL_MEM_MAP \
	_IOWR('R', 19, struct legacy_fastrpc_ioctl_mem_map)
#define LEGACY_FASTRPC_IOCTL_MEM_UNMAP \
	_IOWR('R', 20, struct legacy_fastrpc_ioctl_mem_unmap)
#define LEGACY_FASTRPC_IOCTL_INVOKE_PERF \
	_IOWR('R', 21, struct legacy_fastrpc_ioctl_invoke_perf)
#define LEGACY_FASTRPC_IOCTL_NOTIF_RSP \
	_IOWR('R', 22, struct legacy_fastrpc_ioctl_notif_rsp)
#define LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CREATE \
	_IOWR('R', 23, struct legacy_fastrpc_ioctl_dspsignal_create)
#define LEGACY_FASTRPC_IOCTL_DSPSIGNAL_DESTROY \
	_IOWR('R', 24, struct legacy_fastrpc_ioctl_dspsignal_destroy)
#define LEGACY_FASTRPC_IOCTL_DSPSIGNAL_SIGNAL \
	_IOWR('R', 25, struct legacy_fastrpc_ioctl_dspsignal_signal)
#define LEGACY_FASTRPC_IOCTL_DSPSIGNAL_WAIT \
	_IOWR('R', 26, struct legacy_fastrpc_ioctl_dspsignal_wait)
#define LEGACY_FASTRPC_IOCTL_DSPSIGNAL_CANCEL_WAIT \
	_IOWR('R', 27, struct legacy_fastrpc_ioctl_dspsignal_cancel_wait)

struct legacy_compat_remote_buf {
	compat_uptr_t pv;
	compat_size_t len;
};

struct legacy_compat_remote_dma_handle {
	compat_int_t fd;
	compat_uint_t offset;
};

union legacy_compat_remote_arg {
	struct legacy_compat_remote_buf buf;
	struct legacy_compat_remote_dma_handle dma;
	compat_uint_t h;
};

struct legacy_compat_fastrpc_ioctl_invoke {
	compat_uint_t handle;
	compat_uint_t sc;
	compat_uptr_t pra;
};

struct legacy_compat_fastrpc_ioctl_invoke_fd {
	struct legacy_compat_fastrpc_ioctl_invoke inv;
	compat_uptr_t fds;
};

struct legacy_compat_fastrpc_ioctl_invoke_attrs {
	struct legacy_compat_fastrpc_ioctl_invoke inv;
	compat_uptr_t fds;
	compat_uptr_t attrs;
};

struct legacy_compat_fastrpc_ioctl_invoke_crc {
	struct legacy_compat_fastrpc_ioctl_invoke inv;
	compat_uptr_t fds;
	compat_uptr_t attrs;
	compat_uptr_t crc;
};

struct legacy_compat_fastrpc_ioctl_invoke_perf {
	struct legacy_compat_fastrpc_ioctl_invoke inv;
	compat_uptr_t fds;
	compat_uptr_t attrs;
	compat_uptr_t crc;
	compat_uptr_t perf_kernel;
	compat_uptr_t perf_dsp;
};

struct legacy_compat_fastrpc_ioctl_invoke_async {
	struct legacy_compat_fastrpc_ioctl_invoke inv;
	compat_uptr_t fds;
	compat_uptr_t attrs;
	compat_uptr_t crc;
	compat_uptr_t perf_kernel;
	compat_uptr_t perf_dsp;
	compat_uptr_t job;
};

struct legacy_compat_fastrpc_ioctl_invoke_async_no_perf {
	struct legacy_compat_fastrpc_ioctl_invoke inv;
	compat_uptr_t fds;
	compat_uptr_t attrs;
	compat_uptr_t crc;
	compat_uptr_t job;
};

struct legacy_compat_fastrpc_ioctl_invoke2 {
	compat_uint_t req;
	compat_uptr_t invparam;
	compat_uint_t size;
	compat_int_t err;
};

struct legacy_compat_fastrpc_ioctl_notif_rsp {
	compat_int_t domain;
	compat_int_t session;
	compat_uint_t status;
};

struct legacy_compat_fastrpc_mem_map {
	compat_int_t fd;
	compat_int_t offset;
	compat_uint_t flags;
	compat_uint_t attrs;
	compat_uptr_t vaddrin;
	compat_size_t length;
	compat_u64 vaddrout;
};

struct legacy_compat_fastrpc_ioctl_mem_map {
	compat_int_t version;
	union {
		struct legacy_compat_fastrpc_mem_map m;
		compat_int_t reserved[14];
	};
};

struct legacy_compat_fastrpc_mem_unmap {
	compat_int_t fd;
	compat_u64 vaddr;
	compat_size_t length;
};

struct legacy_compat_fastrpc_ioctl_mem_unmap {
	compat_int_t version;
	union {
		struct legacy_compat_fastrpc_mem_unmap um;
		compat_int_t reserved[10];
	};
};

struct legacy_compat_fastrpc_ioctl_mmap {
	compat_int_t fd;
	compat_uint_t flags;
	compat_uptr_t vaddrin;
	compat_size_t size;
	compat_uptr_t vaddrout;
};

struct legacy_compat_fastrpc_ioctl_mmap_64 {
	compat_int_t fd;
	compat_uint_t flags;
	compat_u64 vaddrin;
	compat_size_t size;
	compat_u64 vaddrout;
};

struct legacy_compat_fastrpc_ioctl_munmap {
	compat_uptr_t vaddrout;
	compat_size_t size;
};

struct legacy_compat_fastrpc_ioctl_munmap_64 {
	compat_u64 vaddrout;
	compat_size_t size;
};

struct legacy_compat_fastrpc_ioctl_munmap_fd {
	compat_int_t fd;
	compat_uint_t flags;
	compat_uptr_t va;
	compat_size_t len;
};

struct legacy_compat_fastrpc_ioctl_init {
	compat_uint_t flags;
	compat_uptr_t file;
	compat_int_t filelen;
	compat_int_t filefd;
	compat_uptr_t mem;
	compat_int_t memlen;
	compat_int_t memfd;
};

struct legacy_compat_fastrpc_ioctl_init_attrs {
	struct legacy_compat_fastrpc_ioctl_init init;
	compat_int_t attrs;
	compat_int_t siglen;
};

struct legacy_compat_fastrpc_ioctl_control {
	compat_uint_t req;
	union {
		struct {
			compat_uint_t enable;
			compat_uint_t latency;
		} lp;
		struct {
			compat_uint_t kalloc_support;
		} kalloc;
		struct {
			compat_uint_t enable;
		} wp;
		struct {
			compat_uint_t timeout;
		} pm;
		struct {
			compat_uint_t sharedcb;
		} smmu;
	};
};

struct legacy_compat_fastrpc_ioctl_capability {
	compat_uint_t domain;
	compat_uint_t attribute_id;
	compat_uint_t capability;
};

#define LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE \
	_IOWR('R', 1, struct legacy_compat_fastrpc_ioctl_invoke)
#define LEGACY_COMPAT_FASTRPC_IOCTL_MMAP \
	_IOWR('R', 2, struct legacy_compat_fastrpc_ioctl_mmap)
#define LEGACY_COMPAT_FASTRPC_IOCTL_MUNMAP \
	_IOWR('R', 3, struct legacy_compat_fastrpc_ioctl_munmap)
#define LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_FD \
	_IOWR('R', 4, struct legacy_compat_fastrpc_ioctl_invoke_fd)
#define LEGACY_COMPAT_FASTRPC_IOCTL_INIT \
	_IOWR('R', 6, struct legacy_compat_fastrpc_ioctl_init)
#define LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_ATTRS \
	_IOWR('R', 7, struct legacy_compat_fastrpc_ioctl_invoke_attrs)
#define LEGACY_COMPAT_FASTRPC_IOCTL_INIT_ATTRS \
	_IOWR('R', 10, struct legacy_compat_fastrpc_ioctl_init_attrs)
#define LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_CRC \
	_IOWR('R', 11, struct legacy_compat_fastrpc_ioctl_invoke_crc)
#define LEGACY_COMPAT_FASTRPC_IOCTL_CONTROL \
	_IOWR('R', 12, struct legacy_compat_fastrpc_ioctl_control)
#define LEGACY_COMPAT_FASTRPC_IOCTL_MUNMAP_FD \
	_IOWR('R', 13, struct legacy_compat_fastrpc_ioctl_munmap_fd)
#define LEGACY_COMPAT_FASTRPC_IOCTL_MMAP_64 \
	_IOWR('R', 14, struct legacy_compat_fastrpc_ioctl_mmap_64)
#define LEGACY_COMPAT_FASTRPC_IOCTL_MUNMAP_64 \
	_IOWR('R', 15, struct legacy_compat_fastrpc_ioctl_munmap_64)
#define LEGACY_COMPAT_FASTRPC_IOCTL_GET_DSP_INFO \
	_IOWR('R', 17, struct legacy_compat_fastrpc_ioctl_capability)
#define LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE2 \
	_IOWR('R', 18, struct legacy_compat_fastrpc_ioctl_invoke2)
#define LEGACY_COMPAT_FASTRPC_IOCTL_MEM_MAP \
	_IOWR('R', 19, struct legacy_compat_fastrpc_ioctl_mem_map)
#define LEGACY_COMPAT_FASTRPC_IOCTL_MEM_UNMAP \
	_IOWR('R', 20, struct legacy_compat_fastrpc_ioctl_mem_unmap)
#define LEGACY_COMPAT_FASTRPC_IOCTL_INVOKE_PERF \
	_IOWR('R', 21, struct legacy_compat_fastrpc_ioctl_invoke_perf)

#endif
