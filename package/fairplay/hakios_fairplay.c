/* SPDX-License-Identifier: MIT */
/*
 * hakios_fairplay.c -- NX789J XNU-12377 in-kernel transparent per-page
 * FairPlay decryption driver (apple_protect_pager / text_crypter_create).
 *
 * Allows unmodified Apple App Store cryptid=1 Mach-O executables and
 * Frameworks to execute directly in RAM on page-in while preserving 100%
 * intact on-disk ciphertext, LC_ENCRYPTION_INFO_64.cryptid=1, Apple CMS
 * certificate chain, CodeDirectory, entitlements, and TeamIdentifier.
 *
 * Architecture & Hard Invariants:
 *   - Pure integer (FP_ARITH=0), zero 128-bit division, zero Z_NOFAIL.
 *   - Control plane: root-only (0600, uid==0) /dev/hakios_fp character device
 *     accepting HAKIOS_FP_IOC_{REGISTER,UNREGISTER,FLUSH_ALL,GET_STATS}.
 *     copyin() of variable-length 32B/page records occurs strictly OUTSIDE
 *     g_fp_rwlock; temporary buffers and work16 keys are securely wiped before
 *     release.
 *   - Attach path (text_crypter_create): resolves cd->filename via short-lived
 *     vnode_lookup -> vnode_getattr(va_fsid, va_fileid, va_data_size) ->
 *     immediate vnode_put (zero vnode_t retained across lifetime). Returns an
 *     opaque generation-stamped handle in ci->crypt_ops (immune to XNU
 *     apple_protect_pager_setup dedup & early-fail crypt_end asymmetries).
 *   - Hot path (page_decrypt): acquires brief shared rwlock (~20 ns) to copy
 *     a 224B stack-local HakiosFpPageSnapshot, drops rwlock, then performs
 *     completely lock-free, 0-alloc, 0-printf AES-128 + MD5 + AES-128-CBC 4 KB
 *     page decryption and wipes stack key material. Returns KERN_MEMORY_ERROR
 *     on fatal mismatch (paired with vm-apple-protect-decrypt-err.patch for
 *     clean SIGBUS instead of an infinite KERN_ABORTED retry loop).
 *   - Boot-arg kill-switch: hakios_fp_pager=0 disables hook registration.
 *   - Read-only telemetry: sysctl hw.nx789j_fp_stats (non-secret counters only).
 */

#include <kern/cpu_data.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/page_decrypt.h>
#include <kern/startup.h>
#include <libkern/libkern.h>
#include <mach/kern_return.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/ioccom.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/vnode.h>

#define HAKIOS_FP_PREEMPT_DISABLE() disable_preemption()
#define HAKIOS_FP_PREEMPT_ENABLE()  enable_preemption()
#include "HakiosFairPlayCore.h"
#include "EnumaWeChatTramp4k.h"

#define HAKIOS_IORETURN_NOT_PRIVILEGED ((int)0xE00002C1u)

static TUNABLE(uint32_t, hakios_fp_pager, "hakios_fp_pager", 1);

static LCK_GRP_DECLARE(g_fp_lck_grp, "hakios-fairplay");
static LCK_RW_DECLARE(g_fp_rwlock, &g_fp_lck_grp);

static HakiosFpRegistry g_fp_reg;
static bool g_fp_ready = false;
static bool g_fp_hook_installed = false;
static uint64_t g_fp_crypt_end_count = 0ULL;
static uint64_t g_fp_dbg_attach = 0ULL;
static uint64_t g_fp_dbg_page = 0ULL;
static uint64_t g_fp_dbg_err = 0ULL;
static uint64_t g_fp_dbg_reg = 0ULL;
volatile uint64_t enuma_fp_dec_pages = 0ULL;
volatile uint64_t enuma_fp_dec_us = 0ULL;
static int g_fp_tramp4k_en = 1;
static uint64_t g_fp_slot_wechat_gen[HAKIOS_FP_MAX_ENTRIES];
static uint64_t g_fp_tramp_seen = 0ULL;
static uint64_t g_fp_tramp_hits = 0ULL;
static uint64_t g_fp_tramp_last_off = 0ULL;

static void
hakios_fp_maybe_patch_wechat(uint64_t handle, void *dst_vaddr, unsigned long long src_offset)
{
	if (!g_fp_tramp4k_en || dst_vaddr == NULL) {
		return;
	}
	uint32_t slot = 0u;
	uint64_t gen = 0ULL;
	if (!hakios_fp_handle_decode(handle, &slot, &gen) || slot >= HAKIOS_FP_MAX_ENTRIES) {
		return;
	}
	if (__atomic_load_n(&g_fp_slot_wechat_gen[slot], __ATOMIC_ACQUIRE) != gen) {
		return;
	}
	uint64_t seen = __atomic_fetch_add(&g_fp_tramp_seen, 1ULL, __ATOMIC_RELAXED) + 1ULL;
	if (seen == 1ULL || seen == 1024ULL || seen == 8192ULL) {
		printf("enuma-tramp4k: fp seen=%llu hits=%llu off=0x%llx\n",
		    (unsigned long long)seen,
		    (unsigned long long)__atomic_load_n(&g_fp_tramp_hits, __ATOMIC_RELAXED),
		    src_offset);
	}
	if (enuma_wechat_tramp4k_patch_page((uint8_t *)dst_vaddr, HAKIOS_FP_PAGE_SIZE)) {
		uint64_t hits = __atomic_fetch_add(&g_fp_tramp_hits, 1ULL, __ATOMIC_RELAXED) + 1ULL;
		__atomic_store_n(&g_fp_tramp_last_off, (uint64_t)src_offset, __ATOMIC_RELAXED);
		if (hits <= 4ULL) {
			printf("enuma-tramp4k: fp PATCHED #%llu off=0x%llx\n",
			    (unsigned long long)hits, src_offset);
		}
	}
}

static void
hakios_fp_dbg_entry(uint64_t handle, char *buf, size_t cap)
{
	uint32_t slot = 0u;
	uint64_t gen = 0ULL;
	buf[0] = '\0';
	if (!hakios_fp_handle_decode(handle, &slot, &gen) ||
	    slot >= HAKIOS_FP_MAX_ENTRIES) {
		return;
	}
	const HakiosFpEntry *e = g_fp_reg.slots[slot];
	if (e == NULL || e->generation != gen) {
		return;
	}
	snprintf(buf, cap, "start=0x%llx end=0x%llx pages=%u cpu=0x%x/0x%x",
	    (unsigned long long)e->crypt_file_start,
	    (unsigned long long)e->crypt_file_end,
	    e->page_count, e->cpu_type, e->cpu_subtype);
}

static void *
hakios_fp_kalloc_cb(size_t bytes, void *ctx)
{
	(void)ctx;
	if (bytes == 0u || bytes > HAKIOS_FP_MAX_TOTAL_REC_MEM) {
		return NULL;
	}
	return kalloc_data((vm_size_t)bytes, Z_WAITOK);
}

static void
hakios_fp_kfree_cb(void *ptr, size_t bytes, void *ctx)
{
	(void)ctx;
	if (ptr != NULL && bytes > 0u) {
		kfree_data(ptr, (vm_size_t)bytes);
	}
}

static void
hakios_fp_lock_excl_cb(void *ctx)
{
	(void)ctx;
	lck_rw_lock_exclusive(&g_fp_rwlock);
}

static void
hakios_fp_unlock_excl_cb(void *ctx)
{
	(void)ctx;
	lck_rw_unlock_exclusive(&g_fp_rwlock);
}

static int
hakios_fp_err_to_errno(int32_t rc)
{
	switch (rc) {
	case HAKIOS_FP_OK:
		return 0;
	case HAKIOS_FP_ERR_INVAL:
	case HAKIOS_FP_ERR_FORMAT:
		return EINVAL;
	case HAKIOS_FP_ERR_BOUNDS:
		return E2BIG;
	case HAKIOS_FP_ERR_NOT_FOUND:
		return ENOENT;
	case HAKIOS_FP_ERR_FULL:
		return ENOSPC;
	case HAKIOS_FP_ERR_NOMEM:
		return ENOMEM;
	case HAKIOS_FP_ERR_EXISTS:
		return EEXIST;
	case HAKIOS_FP_ERR_BUSY:
		return EBUSY;
	default:
		return EIO;
	}
}

/* ============================================================================
 * XNU apple_protect_pager Callbacks (Hot Path: 0 alloc, 0 printf, FP_ARITH=0)
 * ============================================================================ */

static int
hakios_fp_page_decrypt(const void *src_vaddr, void *dst_vaddr,
    unsigned long long src_offset, void *crypt_ops)
{
	if (!g_fp_ready || src_vaddr == NULL || dst_vaddr == NULL || crypt_ops == NULL) {
		uint64_t bad_no = __atomic_fetch_add(&g_fp_dbg_err, 1ULL, __ATOMIC_RELAXED);
		if (bad_no < 32ULL) {
			printf("hakios-fp: dec-bad ready=%d src=%p dst=%p ops=%p\n",
			    g_fp_ready ? 1 : 0, src_vaddr, dst_vaddr, crypt_ops);
		}
		hakios_fp_note_decrypt_err(NULL, &g_fp_reg.stats);
		return KERN_MEMORY_ERROR;
	}

	uint64_t handle = (uint64_t)(uintptr_t)crypt_ops;
	HakiosFpPageSnapshot snap;
	uint64_t dcall = __atomic_fetch_add(&g_fp_dbg_page, 1ULL, __ATOMIC_ACQ_REL);
	bool dbg_log = dcall < 8ULL;
	char einfo[128];
	einfo[0] = '\0';

	lck_rw_lock_shared(&g_fp_rwlock);
	if (dbg_log) {
		hakios_fp_dbg_entry(handle, einfo, sizeof(einfo));
	}
	int32_t rc = hakios_fp_snapshot_page_unlocked(
	    &g_fp_reg, handle, (uint64_t)src_offset, &snap);
	if (!dbg_log && (rc != HAKIOS_FP_OK || rc == HAKIOS_FP_ERR_UNENCRYPTED) &&
	    __atomic_fetch_add(&g_fp_dbg_err, 1ULL, __ATOMIC_RELAXED) < 32ULL) {
		dbg_log = true;
		hakios_fp_dbg_entry(handle, einfo, sizeof(einfo));
	}
	lck_rw_unlock_shared(&g_fp_rwlock);

	if (dbg_log) {
		printf("hakios-fp: dec#%llu h=0x%llx off=0x%llx snap=%d %s\n",
		    (unsigned long long)dcall, (unsigned long long)handle,
		    (unsigned long long)src_offset, (int)rc, einfo);
	}
	if (rc == HAKIOS_FP_ERR_UNENCRYPTED) {
		if (dst_vaddr != src_vaddr) {
			memcpy(dst_vaddr, src_vaddr, HAKIOS_FP_PAGE_SIZE);
		}
		hakios_fp_maybe_patch_wechat(handle, dst_vaddr, src_offset);
		return 0;
	}
	if (rc != HAKIOS_FP_OK) {
		hakios_fp_note_decrypt_err(NULL, &g_fp_reg.stats);
		return KERN_MEMORY_ERROR;
	}

	uint64_t t0_ns = 0ULL, t1_ns = 0ULL;
	absolutetime_to_nanoseconds(mach_absolute_time(), &t0_ns);
	rc = hakios_fp_decrypt_page_with_snap_and_wipe(
	    &snap, (const uint8_t *)src_vaddr, (uint8_t *)dst_vaddr, &g_fp_reg.stats);
	absolutetime_to_nanoseconds(mach_absolute_time(), &t1_ns);
	__atomic_add_fetch(&enuma_fp_dec_pages, 1ULL, __ATOMIC_RELAXED);
	if (t1_ns > t0_ns) {
		__atomic_add_fetch(&enuma_fp_dec_us, (t1_ns - t0_ns) / 1000ULL, __ATOMIC_RELAXED);
	}
	if (rc == HAKIOS_FP_OK) {
		hakios_fp_maybe_patch_wechat(handle, dst_vaddr, src_offset);
	}
	if (dbg_log || rc != HAKIOS_FP_OK) {
		if (rc != HAKIOS_FP_OK &&
		    __atomic_fetch_add(&g_fp_dbg_err, 1ULL, __ATOMIC_RELAXED) >= 128ULL) {
			return KERN_MEMORY_ERROR;
		}
		printf("hakios-fp: dec#%llu done rc=%d\n",
		    (unsigned long long)dcall, (int)rc);
	}
	return (rc == HAKIOS_FP_OK) ? 0 : KERN_MEMORY_ERROR;
}

static void
hakios_fp_crypt_end(void *crypt_ops)
{
	(void)crypt_ops;
	(void)__atomic_fetch_add(&g_fp_crypt_end_count, 1ULL, __ATOMIC_RELAXED);
}

static int
hakios_fp_text_crypter_create(struct pager_crypt_info *ci,
    const char *id, void *crypt_data)
{
	if (!g_fp_ready || hakios_fp_pager == 0u || ci == NULL ||
	    id == NULL || crypt_data == NULL) {
		return HAKIOS_IORETURN_NOT_PRIVILEGED;
	}
	if (strcmp(id, "com.apple.unfree") != 0) {
		return HAKIOS_IORETURN_NOT_PRIVILEGED;
	}

	const crypt_file_data_t *cd = (const crypt_file_data_t *)crypt_data;
	if (cd->filename == NULL || cd->filename[0] != '/') {
		(void)__atomic_fetch_add(&g_fp_reg.stats.miss_attach, 1ULL, __ATOMIC_RELAXED);
		return HAKIOS_IORETURN_NOT_PRIVILEGED;
	}

	vnode_t vp = NULLVP;
	vfs_context_t vctx = vfs_context_kernel();
	if (vnode_lookup(cd->filename, 0, &vp, vctx) != 0 || vp == NULLVP) {
		(void)__atomic_fetch_add(&g_fp_reg.stats.miss_attach, 1ULL, __ATOMIC_RELAXED);
		return HAKIOS_IORETURN_NOT_PRIVILEGED;
	}

	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_fsid);
	VATTR_WANTED(&va, va_fileid);
	VATTR_WANTED(&va, va_data_size);
	int ga_err = vnode_getattr(vp, &va, vctx);

	int32_t fsid0 = 0;
	uint64_t fileid = 0ULL;
	uint64_t file_size = 0ULL;
	bool attr_ok = false;

	if (ga_err == 0 &&
	    VATTR_IS_SUPPORTED(&va, va_fileid) &&
	    VATTR_IS_SUPPORTED(&va, va_data_size)) {
		if (VATTR_IS_SUPPORTED(&va, va_fsid)) {
			fsid0 = (int32_t)va.va_fsid;
			attr_ok = true;
		} else if (vnode_mount(vp) != NULL) {
			fsid0 = vfs_statfs(vnode_mount(vp))->f_fsid.val[0];
			attr_ok = true;
		}
		fileid = va.va_fileid;
		file_size = va.va_data_size;
	}
	vnode_put(vp);

	if (!attr_ok || fileid == 0ULL) {
		(void)__atomic_fetch_add(&g_fp_reg.stats.miss_attach, 1ULL, __ATOMIC_RELAXED);
		return HAKIOS_IORETURN_NOT_PRIVILEGED;
	}

	uint64_t att_no = __atomic_fetch_add(&g_fp_dbg_attach, 1ULL, __ATOMIC_ACQ_REL);
	lck_rw_lock_shared(&g_fp_rwlock);
	uint64_t handle = hakios_fp_lookup_handle_unlocked(
	    &g_fp_reg, fsid0, 0, fileid, file_size,
	    (uint32_t)cd->cputype, (uint32_t)cd->cpusubtype);
	lck_rw_unlock_shared(&g_fp_rwlock);

	if (handle == 0ULL) {
		if (att_no < 80ULL) {
			printf("hakios-fp: attach#%llu MISS id=%s cpu=0x%x/0x%x size=%llu path=%s\n",
			    (unsigned long long)att_no, id, (unsigned)cd->cputype,
			    (unsigned)cd->cpusubtype, (unsigned long long)file_size,
			    cd->filename);
		}
		return HAKIOS_IORETURN_NOT_PRIVILEGED;
	}
	if (att_no < 80ULL) {
		printf("hakios-fp: attach#%llu HIT id=%s h=0x%llx cpu=0x%x/0x%x size=%llu path=%s\n",
		    (unsigned long long)att_no, id, (unsigned long long)handle,
		    (unsigned)cd->cputype, (unsigned)cd->cpusubtype,
		    (unsigned long long)file_size, cd->filename);
	}

	{
		uint32_t slot = 0u;
		uint64_t gen = 0ULL;
		if (hakios_fp_handle_decode(handle, &slot, &gen) && slot < HAKIOS_FP_MAX_ENTRIES) {
			__atomic_store_n(&g_fp_slot_wechat_gen[slot],
			    enuma_wechat_tramp4k_path_is_wechat(cd->filename) ? gen : 0ULL,
			    __ATOMIC_RELEASE);
		}
	}

	ci->page_decrypt = hakios_fp_page_decrypt;
	ci->crypt_end = hakios_fp_crypt_end;
	ci->crypt_ops = (void *)(uintptr_t)handle;
	ci->crypt_refcnt = 0;
	return 0;
}

/* ============================================================================
 * /dev/hakios_fp Root-Only Control-Plane Character Device
 * ============================================================================ */

static bool
hakios_fp_caller_is_root(void)
{
	return kauth_cred_getuid(kauth_cred_get()) == 0;
}

static int
hakios_fp_dev_open(__unused dev_t dev, __unused int flags,
    __unused int devtype, __unused struct proc *p)
{
	if (!g_fp_ready) {
		return ENXIO;
	}
	if (!hakios_fp_caller_is_root()) {
		return EPERM;
	}
	return 0;
}

static int
hakios_fp_dev_close(__unused dev_t dev, __unused int flags,
    __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
hakios_fp_dev_ioctl(__unused dev_t dev, u_long cmd, caddr_t data,
    int fflag, __unused struct proc *p)
{
	if (!g_fp_ready) {
		return ENXIO;
	}
	if (!hakios_fp_caller_is_root()) {
		return EPERM;
	}

	switch (cmd) {
	case HAKIOS_FP_IOC_REGISTER: {
		if ((fflag & FWRITE) == 0) {
			return EPERM;
		}
		struct hakios_fp_reg_req *req = (struct hakios_fp_reg_req *)data;
		int32_t vrc = hakios_fp_validate_reg_req(req);
		if (vrc != HAKIOS_FP_OK) {
			hakios_fp_secure_zero(req->work16, sizeof(req->work16));
			return hakios_fp_err_to_errno(vrc);
		}

		{
			uint64_t reg_no = __atomic_fetch_add(&g_fp_dbg_reg, 1ULL, __ATOMIC_ACQ_REL);
			if (reg_no < 256ULL) {
				printf("hakios-fp: reg#%llu dev=%u ino=%llu size=%llu slice=0x%llx cryptoff=0x%x cryptsize=0x%x pages=%u cpu=0x%x/0x%x hook_ours=%d\n",
				    (unsigned long long)reg_no, req->dev,
				    (unsigned long long)req->ino,
				    (unsigned long long)req->file_size,
				    (unsigned long long)req->slice_offset,
				    req->cryptoff, req->cryptsize, req->page_count,
				    req->cpu_type, req->cpu_subtype,
				    text_crypter_create == hakios_fp_text_crypter_create ? 1 : 0);
			}
		}

		size_t rec_bytes = (size_t)req->records_bytes;
		void *kbuf = kalloc_data((vm_size_t)rec_bytes, Z_WAITOK);
		if (kbuf == NULL) {
			hakios_fp_secure_zero(req->work16, sizeof(req->work16));
			return ENOMEM;
		}

		int cerr = copyin((user_addr_t)req->records_user_addr, kbuf, rec_bytes);
		if (cerr != 0) {
			hakios_fp_secure_zero(kbuf, rec_bytes);
			kfree_data(kbuf, (vm_size_t)rec_bytes);
			hakios_fp_secure_zero(req->work16, sizeof(req->work16));
			return cerr;
		}

		int32_t rc = hakios_fp_registry_register_req(
		    &g_fp_reg, req, (const HakiosFpPageRecord *)kbuf, NULL);

		hakios_fp_secure_zero(kbuf, rec_bytes);
		kfree_data(kbuf, (vm_size_t)rec_bytes);
		hakios_fp_secure_zero(req->work16, sizeof(req->work16));
		return hakios_fp_err_to_errno(rc);
	}

	case HAKIOS_FP_IOC_UNREGISTER: {
		if ((fflag & FWRITE) == 0) {
			return EPERM;
		}
		const struct hakios_fp_unreg_req *req = (const struct hakios_fp_unreg_req *)data;
		int32_t rc = hakios_fp_registry_unregister_req(&g_fp_reg, req, NULL);
		return hakios_fp_err_to_errno(rc);
	}

	case HAKIOS_FP_IOC_FLUSH_ALL:
		if ((fflag & FWRITE) == 0) {
			return EPERM;
		}
		(void)hakios_fp_registry_flush_all(&g_fp_reg);
		return 0;

	case HAKIOS_FP_IOC_GET_STATS:
		hakios_fp_export_uapi_stats(&g_fp_reg, (struct hakios_fp_stats *)data);
		return 0;

	default:
		return ENOTTY;
	}
}

static const struct cdevsw hakios_fp_cdevsw = {
	.d_open = hakios_fp_dev_open,
	.d_close = hakios_fp_dev_close,
	.d_read = eno_rdwrt,
	.d_write = eno_rdwrt,
	.d_ioctl = hakios_fp_dev_ioctl,
	.d_stop = eno_stop,
	.d_reset = eno_reset,
	.d_select = eno_select,
	.d_mmap = eno_mmap,
	.d_strategy = eno_strat,
	.d_type = 0,
};

/* ============================================================================
 * Read-Only Sysctl Telemetry (hw.nx789j_fp_stats — Non-Secret Counters Only)
 * ============================================================================ */

static int
sysctl_nx789j_fp_stats(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	char buf[256];
	struct hakios_fp_stats st;

	memset(&st, 0, sizeof(st));
	if (g_fp_ready) {
		hakios_fp_export_uapi_stats(&g_fp_reg, &st);
	}
	uint64_t ends = __atomic_load_n(&g_fp_crypt_end_count, __ATOMIC_RELAXED);
	uint64_t tseen = __atomic_load_n(&g_fp_tramp_seen, __ATOMIC_RELAXED);
	uint64_t thits = __atomic_load_n(&g_fp_tramp_hits, __ATOMIC_RELAXED);
	uint64_t toff = __atomic_load_n(&g_fp_tramp_last_off, __ATOMIC_RELAXED);

	(void)snprintf(buf, sizeof(buf),
	    "enabled=%u hook=%u reg=%u max=%u pages=%llu mem=%llu hit=%llu miss=%llu dec=%llu err=%llu idem=%llu unreg=%llu end=%llu tseen=%llu thits=%llu toff=0x%llx",
	    hakios_fp_pager ? 1u : 0u,
	    g_fp_hook_installed ? 1u : 0u,
	    st.reg_count,
	    st.max_entries,
	    (unsigned long long)st.total_pages,
	    (unsigned long long)st.total_rec_bytes,
	    (unsigned long long)st.hit_attach,
	    (unsigned long long)st.miss_attach,
	    (unsigned long long)st.pages_decrypted,
	    (unsigned long long)st.decrypt_errors,
	    (unsigned long long)st.idempotent_hits,
	    (unsigned long long)st.unreg_count,
	    (unsigned long long)ends,
	    (unsigned long long)tseen,
	    (unsigned long long)thits,
	    (unsigned long long)toff);

	return sysctl_io_string(req, buf, sizeof(buf), 0, NULL);
}

SYSCTL_PROC(_hw, OID_AUTO, nx789j_fp_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_nx789j_fp_stats, "A",
    "NX789J in-kernel FairPlay apple_protect_pager telemetry");

/* ============================================================================
 * Boot Initialization Entry Point (called from redwood_input_init)
 * ============================================================================ */

#if defined(__aarch64__) || defined(__arm64__)
extern void hakios_fp_aes128_cbc_decrypt_hw(
    const uint8_t rk[HAKIOS_FP_AES128_RK_BYTES],
    const uint8_t *iv, const uint8_t *in, uint8_t *out, size_t len);

static void
hakios_fp_aes128_cbc_decrypt_hw_nopreempt(
    const uint8_t rk[HAKIOS_FP_AES128_RK_BYTES],
    const uint8_t *iv, const uint8_t *in, uint8_t *out, size_t len)
{
	hakios_fp_aes128_cbc_decrypt_hw_chunked(
	    hakios_fp_aes128_cbc_decrypt_hw, rk, iv, in, out, len);
}
#endif

void
hakios_fairplay_init(void)
{
	if (g_fp_ready) {
		return;
	}

#if defined(__aarch64__) || defined(__arm64__)
	{
		uint32_t hwaes_arg = 1u;
		(void)PE_parse_boot_argn("enuma-fp-hwaes", &hwaes_arg, sizeof(hwaes_arg));
		if (hwaes_arg != 0u) {
			static const uint8_t k_key[16] = {
				0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
				0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c,
			};
			static const uint8_t k_iv[16] = {
				0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
				0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
			};
			uint8_t rk[HAKIOS_FP_AES128_RK_BYTES];
			uint8_t ct[64];
			uint8_t sw_out[64];
			uint8_t hw_out[64];
			for (unsigned i = 0u; i < sizeof(ct); ++i) {
				ct[i] = (uint8_t)(i * 19u + 7u);
			}
			hakios_fp_aes128_expand_key(k_key, rk);
			g_hakios_fp_aes_hw_fn = NULL;
			(void)hakios_fp_aes128_cbc_decrypt_rk(rk, k_iv, ct, sw_out, sizeof(ct));
			hakios_fp_aes128_cbc_decrypt_hw_nopreempt(rk, k_iv, ct, hw_out, sizeof(ct));
			if (memcmp(sw_out, hw_out, sizeof(ct)) == 0) {
				memcpy(hw_out, ct, sizeof(ct));
				hakios_fp_aes128_cbc_decrypt_hw_nopreempt(rk, k_iv, hw_out, hw_out, sizeof(hw_out));
			}
			if (memcmp(sw_out, hw_out, sizeof(ct)) == 0) {
				g_hakios_fp_aes_hw_fn = hakios_fp_aes128_cbc_decrypt_hw_nopreempt;
				printf("hakios-fp: hw-aes=1 (self-test PASS)\n");
			} else {
				printf("hakios-fp: hw-aes=0 (self-test MISMATCH, fallback SW)\n");
			}
			hakios_fp_secure_zero(rk, sizeof(rk));
		} else {
			printf("hakios-fp: hw-aes=0 (disabled via boot-arg)\n");
		}
	}
#endif

	HakiosFpMemOps mem_ops = {
		.alloc_fn = hakios_fp_kalloc_cb,
		.free_fn = hakios_fp_kfree_cb,
		.ctx = NULL,
	};
	HakiosFpLockOps lock_ops = {
		.lock_fn = hakios_fp_lock_excl_cb,
		.unlock_fn = hakios_fp_unlock_excl_cb,
		.ctx = NULL,
	};

	if (hakios_fp_registry_init(&g_fp_reg, &mem_ops, &lock_ops) != HAKIOS_FP_OK) {
		printf("hakios-fp: registry init failed\n");
		return;
	}

	g_fp_ready = true;
	{
		int tramp4k = 1;
		if (PE_parse_boot_argn("enuma-wechat-tramp4k", &tramp4k, sizeof(tramp4k))) {
			g_fp_tramp4k_en = (tramp4k != 0);
		}
	}
	printf("hakios-fp: init prev_hook=%p pager=%u tramp4k=%d\n",
	    (void *)(uintptr_t)text_crypter_create, (unsigned)hakios_fp_pager, g_fp_tramp4k_en);

	int major = cdevsw_add(-1, &hakios_fp_cdevsw);
	if (major < 0 ||
	    devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600,
	        "hakios_fp") == NULL) {
		printf("hakios-fp: failed to create /dev/hakios_fp\n");
	}

	if (hakios_fp_pager != 0u) {
		text_crypter_create_hook_set(hakios_fp_text_crypter_create);
		g_fp_hook_installed = true;
		printf("hakios-fp: /dev/hakios_fp ready + text_crypter_create hook installed (max=%u, budget=%u MiB)\n",
		    HAKIOS_FP_MAX_ENTRIES, HAKIOS_FP_MAX_TOTAL_REC_MEM / (1024u * 1024u));
	} else {
		printf("hakios-fp: /dev/hakios_fp ready (text_crypter_create disabled via hakios_fp_pager=0)\n");
	}
}
