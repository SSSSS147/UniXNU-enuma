#!/usr/bin/env python3
"""Rebuild the candidate's existing signed-text fixup diagnostics."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/ubc_subr.c"
PATCHES = (BASE / "patches/xnu/native-4k-signature-hash-cache.patch",
           BASE / "patches/xnu/native-text-fixup.patch")
PACKAGE = DEVICE / "package"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("UBC source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    text = replace_once(
        text,
        "#include <sys/codesign.h>\n",
        "#include <sys/codesign.h>\n"
        "#include <sys/namei.h>\n"
        "#include \"EnumaWeChatTramp4k.h\"\n"
        "#include \"EnumaCs4kCache.h\"\n"
        "extern void appsync_trust_user_code(struct vnode *vp, const uint8_t cdhash[20], uint8_t hash_type);\n"
        "static int enuma_wechat_tramp4k_en = 1;\n"
        "static uint32_t enuma_wechat_tramp4k_ubc_seen = 0;\n"
        "static uint32_t enuma_wechat_tramp4k_ubc_hits = 0;\n"
        "static uint64_t enuma_wechat_tramp4k_ubc_last_off = 0;\n",
    )
    text = replace_once(
        text,
        "uint32_t cs_text_fixup_applied;",
        'uint32_t cs_text_fixup_applied;\n#include "EnumaFixupReport.inc"',
    )
    text = replace_once(
        text,
        "\t/* Perform 1st stage reconstitution */\n"
        "\terror = reconstitute_code_signature(&tmp_blob);\n"
        "\tif (error != 0) {\n"
        "\t\tgoto out;\n"
        "\t}\n",
        "\t/* Perform 1st stage reconstitution */\n"
        "\terror = reconstitute_code_signature(&tmp_blob);\n"
        "\tif (error != 0) {\n"
        "\t\tgoto out;\n"
        "\t}\n"
        "\tappsync_trust_user_code(vp, tmp_blob.csb_cdhash, cd ? cd->hashType : 0);\n",
    )
    text = replace_once(text, "\t\tif (os_atomic_inc(&cs_text_fixup_applied, relaxed) <= 16) {",
        "\t\tuint32_t applied = os_atomic_inc(&cs_text_fixup_applied, relaxed);\n"
        "\t\tif (i < 8) {\n\t\t\tos_atomic_or(&enuma_fx_bits, (uint8_t)(1u << i), release);\n"
        "\t\t}\n\t\tif (applied <= 16) {")
    text = replace_once(text, "cs_text_fixup_init(void)\n{\n",
        'cs_text_fixup_init(void)\n{\n\tint diag = 0;\n'
        '\tint tramp4k = 1;\n'
        '\tPE_parse_boot_argn("enuma-fx-diag", &diag, sizeof(diag));\n'
        '\tif (PE_parse_boot_argn("enuma-wechat-tramp4k", &tramp4k, sizeof(tramp4k)))\n'
        '\t\tenuma_wechat_tramp4k_en = (tramp4k != 0);\n'
        "\tenuma_fxd_enabled = (diag == 1);\n")
    text = replace_once(text, "cs_text_fixup_page(struct vnode *vp, memory_object_offset_t page_offset, void *kva)\n{\n\tuint32_t written = 0;\n",
        "cs_text_fixup_page(struct vnode *vp, memory_object_offset_t page_offset, void *kva)\n{\n"
        "\tuint32_t written = 0;\n"
        "\tENUMA_FXD_INC(enuma_fxd_fx);\n"
        "\tif (PAGE_SIZE == ENUMA_WECHAT_TRAMP4K_PAGE_SIZE && enuma_wechat_tramp4k_en &&\n"
        "\t    vp != NULLVP && vp->v_name != NULL && strcmp(vp->v_name, \"WeChat\") == 0) {\n"
        "\t\tuint32_t seen = os_atomic_inc(&enuma_wechat_tramp4k_ubc_seen, relaxed);\n"
        "\t\tif (seen == 1 || seen == 1024 || seen == 8192) {\n"
        "\t\t\tprintf(\"enuma-tramp4k: ubc seen=%u hits=%u off=0x%llx\\n\",\n"
        "\t\t\t    seen, enuma_wechat_tramp4k_ubc_hits, (unsigned long long)page_offset);\n"
        "\t\t}\n"
        "\t\tif (enuma_wechat_tramp4k_patch_page((uint8_t *)kva, PAGE_SIZE)) {\n"
        "\t\t\twritten++;\n"
        "\t\t\tuint32_t hits = os_atomic_inc(&enuma_wechat_tramp4k_ubc_hits, relaxed);\n"
        "\t\t\tenuma_wechat_tramp4k_ubc_last_off = (uint64_t)page_offset;\n"
        "\t\t\tif (hits <= 4) {\n"
        "\t\t\t\tprintf(\"enuma-tramp4k: ubc PATCHED #%u off=0x%llx\\n\",\n"
        "\t\t\t\t    hits, (unsigned long long)page_offset);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n")
    for anchor, addition in (
        ("\t\tif (f->offset < page_offset || f->offset + f->length > page_offset + PAGE_SIZE) {\n",
         "\t\t\tENUMA_FXD_INC(enuma_fxd_range);\n"),
        ("\t\tif (vp == NULLVP || vp->v_name == NULL || strcmp(vp->v_name, f->name) != 0) {\n",
         "\t\t\tENUMA_FXD_INC(enuma_fxd_vnode);\n"),
        ("\t\tuint8_t *at = (uint8_t *)kva + (f->offset - page_offset);\n",
         "\t\tENUMA_FXD_INC(enuma_fxd_page);\n"),
        ("\t\tif (memcmp(at, f->original, f->length) != 0) {\n",
         "\t\t\tENUMA_FXD_INC(enuma_fxd_bytes);\n"),
    ):
        text = replace_once(text, anchor, addition + anchor if "uint8_t *at" in anchor else anchor + addition)

    # Port 8-core parallel cs_native4k_prepare (cs_native4k_pass, cs-parallel=1 default,
    # sub0_ctx reuse saving 25% SHA-256) so launchd validates 3.07 GiB dyld_shared_cache
    # across all 8 cores in parallel on cold boot.
    text = replace_once(
        text,
        "uint64_t cs_native4k_read_ticks = 0, cs_native4k_hash_ticks = 0, cs_native4k_bytes = 0;\n",
        "unsigned long cs_native4k_parallel_blobs = 0;\n"
        "unsigned long cs_native4k_cache_hits = 0;\n"
        "unsigned long cs_native4k_cache_misses = 0;\n"
        "unsigned long cs_native4k_cache_writes = 0;\n"
        "static _Atomic uint64_t cs_native4k_tmp_seq = 0;\n"
        "extern int unlink1(vfs_context_t, vnode_t, user_addr_t, enum uio_seg, int);\n"
        "uint64_t cs_native4k_read_ticks = 0, cs_native4k_hash_ticks = 0, cs_native4k_wall_ticks = 0, cs_native4k_bytes = 0;\n"
        "extern boolean_t PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);\n"
        "extern kern_return_t thread_terminate(thread_t thread);\n"
        "extern unsigned int ml_get_cpu_count(void);\n"
        "#ifndef CS_NATIVE4K_CHUNK\n"
        "#define CS_NATIVE4K_CHUNK (1024 * 1024)\n"
        "#endif\n"
        "#ifndef CS_NATIVE4K_UNCACHED\n"
        "#define CS_NATIVE4K_UNCACHED (32 * 1024 * 1024)\n"
        "#endif\n"
        "struct cs_native4k_pass {\n"
        "\tvnode_t                 vp;\n"
        "\tstruct cs_blob          *blob;\n"
        "\tconst CS_CodeDirectory  *cd;\n"
        "\tconst struct cs_hash    *md;\n"
        "\tvm_offset_t             storage;\n"
        "\tuint64_t                limit;\n"
        "\tint                     ioflags;\n"
        "\tkauth_cred_t            cred;\n"
        "\t_Atomic uint64_t        next;\n"
        "\t_Atomic int             error;\n"
        "\tlck_mtx_t               lock;\n"
        "\tunsigned int            helpers;\n"
        "};\n"
        "static LCK_GRP_DECLARE(cs_native4k_pass_grp, \"cs_native4k_pass\");\n"
        "static bool\n"
        "cs_native4k_parallel_enabled(void)\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tint state = os_atomic_load(&cached, relaxed);\n"
        "\tif (__improbable(state < 0)) {\n"
        "\t\tuint32_t opt = 1;\n"
        "\t\t(void)PE_parse_boot_argn(\"cs-parallel\", &opt, sizeof(opt));\n"
        "\t\tstate = (opt != 0) ? 1 : 0;\n"
        "\t\tos_atomic_store(&cached, state, relaxed);\n"
        "\t}\n"
        "\treturn state != 0;\n"
        "}\n"
        "static bool\n"
        "cs_native4k_disk_enabled(void)\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tint state = os_atomic_load(&cached, relaxed);\n"
        "\tif (__improbable(state < 0)) {\n"
        "\t\tuint32_t opt = 1;\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-cs4k-disk\", &opt, sizeof(opt));\n"
        "\t\tstate = (opt != 0) ? 1 : 0;\n"
        "\t\tos_atomic_store(&cached, state, relaxed);\n"
        "\t}\n"
        "\treturn state != 0;\n"
        "}\n"
        "static bool\n"
        "cs_native4k_disk_load(const CS_CodeDirectory *cd, const struct cs_hash *md,\n"
        "    const uint8_t cdhash[20], uint64_t limit, uint64_t hash_count,\n"
        "    vm_offset_t storage, size_t payload_bytes)\n"
        "{\n"
        "\tif (!cs_native4k_disk_enabled() || cd == NULL || md == NULL || cdhash == NULL ||\n"
        "\t    cd->hashType != CS_HASHTYPE_SHA256 || md->cs_size != 32 ||\n"
        "\t    limit < ENUMA_CS4K_MIN_LIMIT_BYTES) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tchar path[96];\n"
        "\tif (enuma_cs4k_cache_path(cdhash, path, sizeof(path)) != 0) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tvfs_context_t vctx = vfs_context_kernel();\n"
        "\tvnode_t cvp = NULLVP;\n"
        "\tif (vnode_open(path, FREAD, 0, 0, &cvp, vctx) != 0 || cvp == NULLVP) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tstruct enuma_cs4k_cache_hdr hdr;\n"
        "\tint resid = 0;\n"
        "\tbool ok = false;\n"
        "\tif (vn_rdwr(UIO_READ, cvp, (caddr_t)&hdr, (int)sizeof(hdr), 0,\n"
        "\t    UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(vctx), &resid, current_proc()) == 0 &&\n"
        "\t    resid == 0 && hdr.magic == ENUMA_CS4K_CACHE_MAGIC &&\n"
        "\t    hdr.version == ENUMA_CS4K_CACHE_VERSION && hdr.hash_type == cd->hashType &&\n"
        "\t    hdr.cs_size == md->cs_size && hdr.code_limit == limit &&\n"
        "\t    hdr.hash_count == hash_count) {\n"
        "\t\tsize_t off = 0;\n"
        "\t\tbool read_ok = true;\n"
        "\t\twhile (off < payload_bytes) {\n"
        "\t\t\tsize_t step = MIN(payload_bytes - off, (size_t)CS_NATIVE4K_CHUNK);\n"
        "\t\t\tresid = 0;\n"
        "\t\t\tif (vn_rdwr(UIO_READ, cvp, (caddr_t)(storage + off), (int)step,\n"
        "\t\t\t    (off_t)(sizeof(hdr) + off), UIO_SYSSPACE, IO_NOAUTH,\n"
        "\t\t\t    vfs_context_ucred(vctx), &resid, current_proc()) != 0 || resid != 0) {\n"
        "\t\t\t\tread_ok = false;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\toff += step;\n"
        "\t\t}\n"
        "\t\tif (read_ok) {\n"
        "\t\t\tunion cs_hash_union hctx;\n"
        "\t\t\tuint8_t digest[CS_HASH_MAX_SIZE];\n"
        "\t\t\tmd->cs_init(&hctx);\n"
        "\t\t\tmd->cs_update(&hctx, (const void *)storage, payload_bytes);\n"
        "\t\t\tmd->cs_final(digest, &hctx);\n"
        "\t\t\tok = (enuma_cs4k_hdr_valid(&hdr, cd->hashType, md->cs_size, limit,\n"
        "\t\t\t    hash_count, cdhash, digest) != 0);\n"
        "\t\t}\n"
        "\t}\n"
        "\tvnode_close(cvp, FREAD, vctx);\n"
        "\treturn ok;\n"
        "}\n"
        "static void\n"
        "cs_native4k_disk_store(const CS_CodeDirectory *cd, const struct cs_hash *md,\n"
        "    const uint8_t cdhash[20], uint64_t limit, uint64_t hash_count,\n"
        "    vm_offset_t storage, size_t payload_bytes)\n"
        "{\n"
        "\tif (!cs_native4k_disk_enabled() || cd == NULL || md == NULL || cdhash == NULL ||\n"
        "\t    cd->hashType != CS_HASHTYPE_SHA256 || md->cs_size != 32 ||\n"
        "\t    limit < ENUMA_CS4K_MIN_LIMIT_BYTES) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tchar path[128];\n"
        "\tchar tmp_path[128];\n"
        "\tif (enuma_cs4k_cache_path(cdhash, path, sizeof(path)) != 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tuint64_t seq = os_atomic_inc(&cs_native4k_tmp_seq, relaxed);\n"
        "\tif (enuma_cs4k_cache_tmp_path(cdhash, seq, tmp_path, sizeof(tmp_path)) != 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tvfs_context_t vctx = vfs_context_kernel();\n"
        "\tvnode_t dvp = NULLVP;\n"
        "\tif (vnode_lookup(ENUMA_CS4K_CACHE_DIR, 0, &dvp, vctx) != 0 || dvp == NULLVP) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tvnode_put(dvp);\n"
        "\tvnode_t cvp = NULLVP;\n"
        "\tif (vnode_open(tmp_path, O_CREAT | O_EXCL | FWRITE, 0644, 0, &cvp, vctx) != 0 || cvp == NULLVP) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tstruct enuma_cs4k_cache_hdr hdr;\n"
        "\tmemset(&hdr, 0, sizeof(hdr));\n"
        "\thdr.magic = ENUMA_CS4K_CACHE_MAGIC;\n"
        "\thdr.version = ENUMA_CS4K_CACHE_VERSION;\n"
        "\thdr.hash_type = cd->hashType;\n"
        "\thdr.cs_size = md->cs_size;\n"
        "\thdr.code_limit = limit;\n"
        "\thdr.hash_count = hash_count;\n"
        "\tmemcpy(hdr.cdhash, cdhash, 20);\n"
        "\tunion cs_hash_union hctx;\n"
        "\tmd->cs_init(&hctx);\n"
        "\tmd->cs_update(&hctx, (const void *)storage, payload_bytes);\n"
        "\tmd->cs_final(hdr.table_sha256, &hctx);\n"
        "\tint resid = 0;\n"
        "\tbool ok = (vn_rdwr(UIO_WRITE, cvp, (caddr_t)&hdr, (int)sizeof(hdr), 0,\n"
        "\t    UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(vctx), &resid, current_proc()) == 0 && resid == 0);\n"
        "\tfor (size_t off = 0; ok && off < payload_bytes; ) {\n"
        "\t\tsize_t step = MIN(payload_bytes - off, (size_t)CS_NATIVE4K_CHUNK);\n"
        "\t\tresid = 0;\n"
        "\t\tif (vn_rdwr(UIO_WRITE, cvp, (caddr_t)(storage + off), (int)step,\n"
        "\t\t    (off_t)(sizeof(hdr) + off), UIO_SYSSPACE, IO_NOAUTH,\n"
        "\t\t    vfs_context_ucred(vctx), &resid, current_proc()) != 0 || resid != 0) {\n"
        "\t\t\tok = false;\n"
        "\t\t}\n"
        "\t\toff += step;\n"
        "\t}\n"
        "\tvnode_close(cvp, FWRITE, vctx);\n"
        "\tint rename_err = EIO;\n"
        "\tif (ok) {\n"
        "\t\tstruct nameidata fromnd, tond;\n"
        "\t\tstruct vnode_attr fvap, tvap;\n"
        "\t\tVATTR_INIT(&fvap);\n"
        "\t\tVATTR_INIT(&tvap);\n"
        "\t\tNDINIT(&fromnd, DELETE, OP_RENAME, WANTPARENT | NOFOLLOW,\n"
        "\t\t    UIO_SYSSPACE, CAST_USER_ADDR_T(tmp_path), vctx);\n"
        "\t\trename_err = namei(&fromnd);\n"
        "\t\tif (rename_err == 0) {\n"
        "\t\t\tNDINIT(&tond, RENAME, OP_RENAME, WANTPARENT | NOFOLLOW,\n"
        "\t\t\t    UIO_SYSSPACE, CAST_USER_ADDR_T(path), vctx);\n"
        "\t\t\trename_err = namei(&tond);\n"
        "\t\t\tif (rename_err == 0) {\n"
        "\t\t\t\tvnode_t fvp = fromnd.ni_vp;\n"
        "\t\t\t\tvnode_t fdvp = fromnd.ni_dvp;\n"
        "\t\t\t\tvnode_t tvp = tond.ni_vp;\n"
        "\t\t\t\tvnode_t tdvp = tond.ni_dvp;\n"
        "\t\t\t\tconst char *oname = fvp ? fvp->v_name : NULL;\n"
        "\t\t\t\tvnode_t oparent = fvp ? fvp->v_parent : NULLVP;\n"
        "\t\t\t\trename_err = vn_rename(fdvp, &fvp, &fromnd.ni_cnd, &fvap,\n"
        "\t\t\t\t    tdvp, &tvp, &tond.ni_cnd, &tvap, 0, vctx);\n"
        "\t\t\t\tif (rename_err == 0 && fvp != NULLVP &&\n"
        "\t\t\t\t    oname == fvp->v_name && oparent == fvp->v_parent) {\n"
        "\t\t\t\t\tvnode_update_identity(fvp, tdvp, tond.ni_cnd.cn_nameptr,\n"
        "\t\t\t\t\t    tond.ni_cnd.cn_namelen, tond.ni_cnd.cn_hash, VNODE_UPDATE_NAME);\n"
        "\t\t\t\t}\n"
        "\t\t\t\tnameidone(&tond);\n"
        "\t\t\t\tif (tvp != NULLVP) {\n"
        "\t\t\t\t\tvnode_put(tvp);\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (tdvp != NULLVP) {\n"
        "\t\t\t\t\tvnode_put(tdvp);\n"
        "\t\t\t\t}\n"
        "\t\t\t\tnameidone(&fromnd);\n"
        "\t\t\t\tif (fvp != NULLVP) {\n"
        "\t\t\t\t\tvnode_put(fvp);\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (fdvp != NULLVP) {\n"
        "\t\t\t\t\tvnode_put(fdvp);\n"
        "\t\t\t\t}\n"
        "\t\t\t} else {\n"
        "\t\t\t\tnameidone(&fromnd);\n"
        "\t\t\t\tif (fromnd.ni_vp != NULLVP) {\n"
        "\t\t\t\t\tvnode_put(fromnd.ni_vp);\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (fromnd.ni_dvp != NULLVP) {\n"
        "\t\t\t\t\tvnode_put(fromnd.ni_dvp);\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (ok && rename_err == 0) {\n"
        "\t\tos_atomic_inc(&cs_native4k_cache_writes, relaxed);\n"
        "\t} else {\n"
        "\t\t(void)unlink1(vctx, NULLVP, CAST_USER_ADDR_T(tmp_path), UIO_SYSSPACE, 0);\n"
        "\t}\n"
        "}\n"
        "static void\n"
        "cs_native4k_pass_run(struct cs_native4k_pass *pass)\n"
        "{\n"
        "\tconst CS_CodeDirectory *cd = pass->cd;\n"
        "\tconst struct cs_hash *md = pass->md;\n"
        "\tconst struct cs_blob *blob = pass->blob;\n"
        "\tuint8_t *buffer = kalloc_data(CS_NATIVE4K_CHUNK, Z_WAITOK);\n"
        "\tint error = 0;\n"
        "\tif (buffer == NULL) {\n"
        "\t\terror = ENOMEM;\n"
        "\t}\n"
        "\twhile (error == 0 && os_atomic_load(&pass->error, relaxed) == 0) {\n"
        "\t\tconst uint64_t chunk = os_atomic_add_orig(&pass->next, (uint64_t)CS_NATIVE4K_CHUNK, relaxed);\n"
        "\t\tif (chunk >= pass->limit) {\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tsize_t chunk_length = MIN((uint64_t)CS_NATIVE4K_CHUNK, pass->limit - chunk);\n"
        "\t\tint resid = 0;\n"
        "\t\toff_t position;\n"
        "\t\tif (os_add_overflow(blob->csb_base_offset, (off_t)chunk, &position)) {\n"
        "\t\t\terror = EOVERFLOW;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tconst uint64_t read_start = mach_absolute_time();\n"
        "\t\terror = vn_rdwr(UIO_READ, pass->vp, (caddr_t)buffer, (int)chunk_length, position,\n"
        "\t\t    UIO_SYSSPACE, pass->ioflags, pass->cred, &resid, current_proc());\n"
        "\t\tconst uint64_t hash_start = mach_absolute_time();\n"
        "\t\tos_atomic_add(&cs_native4k_read_ticks, hash_start - read_start, relaxed);\n"
        "\t\tos_atomic_add(&cs_native4k_bytes, (uint64_t)chunk_length, relaxed);\n"
        "\t\tif (error || resid) {\n"
        "\t\t\terror = error ? error : EIO;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tfor (size_t block = 0; block < chunk_length && error == 0; block += 16384) {\n"
        "\t\t\tunion cs_hash_union ctx, sub0_ctx;\n"
        "\t\t\tuint8_t digest[CS_HASH_MAX_SIZE];\n"
        "\t\t\tconst uint8_t *expected;\n"
        "\t\t\tconst uint8_t *data = buffer + block;\n"
        "\t\t\tconst char *lower = blob->csb_mem_kaddr;\n"
        "\t\t\tconst char *upper = lower + blob->csb_mem_size;\n"
        "\t\t\tconst size_t length = MIN((size_t)16384, chunk_length - block);\n"
        "\t\t\tconst size_t sub0_bytes = MIN((size_t)PAGE_SIZE, length);\n"
        "\t\t\tconst uint64_t offset = chunk + block;\n"
        "\t\t\texpected = hashes(cd, (uint32_t)(offset >> 14), md->cs_size, lower, upper);\n"
        "\t\t\tif (expected == NULL) {\n"
        "\t\t\t\terror = EBADEXEC;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tmd->cs_init(&ctx);\n"
        "\t\t\tmd->cs_update(&ctx, data, sub0_bytes);\n"
        "\t\t\tsub0_ctx = ctx;\n"
        "\t\t\tif (length > sub0_bytes) {\n"
        "\t\t\t\tmd->cs_update(&ctx, data + sub0_bytes, length - sub0_bytes);\n"
        "\t\t\t}\n"
        "\t\t\tmd->cs_final(digest, &ctx);\n"
        "\t\t\tif (bcmp(expected, digest, md->cs_size)) {\n"
        "\t\t\t\tos_atomic_inc(&cs_validate_page_bad_hash, relaxed);\n"
        "\t\t\t\terror = EBADEXEC;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tos_atomic_inc(&cs_native4k_full_blocks, relaxed);\n"
        "\t\t\tif (length > sub0_bytes) {\n"
        "\t\t\t\tmd->cs_final(digest, &sub0_ctx);\n"
        "\t\t\t}\n"
        "\t\t\tmemcpy((void *)(pass->storage + ((offset >> PAGE_SHIFT) * md->cs_size)), digest, md->cs_size);\n"
        "\t\t\tfor (size_t sub = PAGE_SIZE; sub < length; sub += PAGE_SIZE) {\n"
        "\t\t\t\tsize_t bytes = MIN((size_t)PAGE_SIZE, length - sub);\n"
        "\t\t\t\tvm_size_t index = (offset + sub) >> PAGE_SHIFT;\n"
        "\t\t\t\tmd->cs_init(&ctx);\n"
        "\t\t\t\tmd->cs_update(&ctx, data + sub, bytes);\n"
        "\t\t\t\tmd->cs_final(digest, &ctx);\n"
        "\t\t\t\tmemcpy((void *)(pass->storage + index * md->cs_size), digest, md->cs_size);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tos_atomic_add(&cs_native4k_hash_ticks, mach_absolute_time() - hash_start, relaxed);\n"
        "\t}\n"
        "\tif (error != 0) {\n"
        "\t\tint none = 0;\n"
        "\t\t(void)os_atomic_cmpxchgv(&pass->error, 0, error, &none, relaxed);\n"
        "\t}\n"
        "\tif (buffer != NULL) {\n"
        "\t\tkfree_data(buffer, CS_NATIVE4K_CHUNK);\n"
        "\t}\n"
        "}\n"
        "static void\n"
        "cs_native4k_pass_helper(void *parameter, __unused wait_result_t result)\n"
        "{\n"
        "\tstruct cs_native4k_pass *pass = parameter;\n"
        "\tcs_native4k_pass_run(pass);\n"
        "\tlck_mtx_lock(&pass->lock);\n"
        "\tif (--pass->helpers == 0) {\n"
        "\t\twakeup(&pass->helpers);\n"
        "\t}\n"
        "\tlck_mtx_unlock(&pass->lock);\n"
        "\tthread_terminate(current_thread());\n"
        "}\n",
    )
    text = replace_once(
        text,
        "\tbuffer = kalloc_data(CS_NATIVE4K_CHUNK, Z_WAITOK);\n"
        "\tif (buffer == NULL) {\n"
        "\t\terror = ENOMEM;\n"
        "\t\tgoto out;\n"
        "\t}\n"
        "\t/* Executables are faulted in right after their signature is added and stay cached. */\n"
        "\tioflags = limit > CS_NATIVE4K_UNCACHED ? IO_NOCACHE : 0;\n"
        "\tfor (chunk = 0; chunk < limit; chunk += CS_NATIVE4K_CHUNK) {\n"
        "\t\tsize_t chunk_length = MIN((uint64_t)CS_NATIVE4K_CHUNK, limit - chunk);\n"
        "\t\tint resid = 0;\n"
        "\t\toff_t position;\n"
        "\t\tif (os_add_overflow(blob->csb_base_offset, (off_t)chunk, &position)) {\n"
        "\t\t\terror = EOVERFLOW;\n"
        "\t\t\tgoto out;\n"
        "\t\t}\n"
        "\t\tconst uint64_t read_start = mach_absolute_time();\n"
        "\t\terror = vn_rdwr(UIO_READ, vp, (caddr_t)buffer, (int)chunk_length, position,\n"
        "\t\t    UIO_SYSSPACE, ioflags, vfs_context_ucred(vfs_context_current()),\n"
        "\t\t    &resid, current_proc());\n"
        "\t\tconst uint64_t hash_start = mach_absolute_time();\n"
        "\t\tos_atomic_add(&cs_native4k_read_ticks, hash_start - read_start, relaxed);\n"
        "\t\tos_atomic_add(&cs_native4k_bytes, (uint64_t)chunk_length, relaxed);\n"
        "\t\tif (error || resid) {\n"
        "\t\t\terror = error ? error : EIO;\n"
        "\t\t\tgoto out;\n"
        "\t\t}\n"
        "\t\tfor (size_t block = 0; block < chunk_length; block += 16384) {\n"
        "\t\t\tunion cs_hash_union ctx;\n"
        "\t\t\tuint8_t digest[CS_HASH_MAX_SIZE];\n"
        "\t\t\tconst uint8_t *expected;\n"
        "\t\t\tconst uint8_t *data = buffer + block;\n"
        "\t\t\tconst char *lower = blob->csb_mem_kaddr;\n"
        "\t\t\tconst char *upper = lower + blob->csb_mem_size;\n"
        "\t\t\tsize_t length = MIN((size_t)16384, chunk_length - block);\n"
        "\t\t\toffset = chunk + block;\n"
        "\t\t\texpected = hashes(cd, (uint32_t)(offset >> 14), md->cs_size, lower, upper);\n"
        "\t\t\tif (expected == NULL) {\n"
        "\t\t\t\terror = EBADEXEC;\n"
        "\t\t\t\tgoto out;\n"
        "\t\t\t}\n"
        "\t\t\tmd->cs_init(&ctx);\n"
        "\t\t\tmd->cs_update(&ctx, data, length);\n"
        "\t\t\tmd->cs_final(digest, &ctx);\n"
        "\t\t\tif (bcmp(expected, digest, md->cs_size)) {\n"
        "\t\t\t\tos_atomic_inc(&cs_validate_page_bad_hash, relaxed);\n"
        "\t\t\t\terror = EBADEXEC;\n"
        "\t\t\t\tgoto out;\n"
        "\t\t\t}\n"
        "\t\t\tos_atomic_inc(&cs_native4k_full_blocks, relaxed);\n"
        "\t\t\tfor (size_t sub = 0; sub < length; sub += PAGE_SIZE) {\n"
        "\t\t\t\tsize_t bytes = MIN((size_t)PAGE_SIZE, length - sub);\n"
        "\t\t\t\tvm_size_t index = (offset + sub) >> PAGE_SHIFT;\n"
        "\t\t\t\tmd->cs_init(&ctx);\n"
        "\t\t\t\tmd->cs_update(&ctx, data + sub, bytes);\n"
        "\t\t\t\tmd->cs_final(digest, &ctx);\n"
        "\t\t\t\tmemcpy((void *)(storage + index * md->cs_size), digest, md->cs_size);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tos_atomic_add(&cs_native4k_hash_ticks, mach_absolute_time() - hash_start, relaxed);\n"
        "\t}\n",
        "\t(void)offset; (void)chunk; (void)ioflags;\n"
        "\tconst uint64_t wall_start = mach_absolute_time();\n"
        "\tif (cs_native4k_disk_load(cd, md, blob->csb_cdhash, limit, count, storage, allocation)) {\n"
        "\t\tos_atomic_inc(&cs_native4k_cache_hits, relaxed);\n"
        "\t\tos_atomic_add(&cs_native4k_wall_ticks, mach_absolute_time() - wall_start, relaxed);\n"
        "\t\tgoto cache_ready;\n"
        "\t}\n"
        "\tif (limit >= ENUMA_CS4K_MIN_LIMIT_BYTES) {\n"
        "\t\tos_atomic_inc(&cs_native4k_cache_misses, relaxed);\n"
        "\t}\n"
        "\tstruct cs_native4k_pass pass = {\n"
        "\t\t.vp = vp, .blob = blob, .cd = cd, .md = md, .storage = storage, .limit = limit,\n"
        "\t\t.ioflags = (limit > CS_NATIVE4K_UNCACHED ? IO_NOCACHE : 0) | IO_NOAUTH,\n"
        "\t\t.cred = vfs_context_ucred(vfs_context_current()),\n"
        "\t};\n"
        "\tlck_mtx_init(&pass.lock, &cs_native4k_pass_grp, LCK_ATTR_NULL);\n"
        "\tif (limit > CS_NATIVE4K_UNCACHED && cs_native4k_parallel_enabled()) {\n"
        "\t\tconst uint64_t chunks = (limit + CS_NATIVE4K_CHUNK - 1) / CS_NATIVE4K_CHUNK;\n"
        "\t\tconst unsigned int ncpus = ml_get_cpu_count();\n"
        "\t\tbool spawned = false;\n"
        "\t\tfor (unsigned int cpu = 1; cpu < ncpus && (uint64_t)cpu < chunks; cpu++) {\n"
        "\t\t\tthread_t helper = THREAD_NULL;\n"
        "\t\t\tlck_mtx_lock(&pass.lock);\n"
        "\t\t\tpass.helpers++;\n"
        "\t\t\tlck_mtx_unlock(&pass.lock);\n"
        "\t\t\tif (kernel_thread_start(cs_native4k_pass_helper, &pass, &helper) != KERN_SUCCESS) {\n"
        "\t\t\t\tlck_mtx_lock(&pass.lock);\n"
        "\t\t\t\tpass.helpers--;\n"
        "\t\t\t\tlck_mtx_unlock(&pass.lock);\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tthread_deallocate(helper);\n"
        "\t\t\tspawned = true;\n"
        "\t\t}\n"
        "\t\tif (spawned) {\n"
        "\t\t\tos_atomic_inc(&cs_native4k_parallel_blobs, relaxed);\n"
        "\t\t}\n"
        "\t}\n"
        "\tcs_native4k_pass_run(&pass);\n"
        "\tlck_mtx_lock(&pass.lock);\n"
        "\twhile (pass.helpers != 0) {\n"
        "\t\t(void)msleep(&pass.helpers, &pass.lock, PVFS, \"cs_native4k\", NULL);\n"
        "\t}\n"
        "\tlck_mtx_unlock(&pass.lock);\n"
        "\tlck_mtx_destroy(&pass.lock, &cs_native4k_pass_grp);\n"
        "\tos_atomic_add(&cs_native4k_wall_ticks, mach_absolute_time() - wall_start, relaxed);\n"
        "\terror = os_atomic_load(&pass.error, relaxed);\n"
        "\tif (error != 0) {\n"
        "\t\tgoto out;\n"
        "\t}\n"
        "\tcs_native4k_disk_store(cd, md, blob->csb_cdhash, limit, count, storage, allocation);\n"
        "cache_ready:\n",
    )
    text = replace_once(
        text,
        "out:\n\tkfree_data(buffer, CS_NATIVE4K_CHUNK);\n",
        "out:\n\t(void)buffer;\n",
    )
    return text


def stage_report(text):
    text = replace_once(text, "static uint8_t enuma_fx_bits;",
                        '#include "EnumaFixupDiag.inc"\nstatic uint8_t enuma_fx_bits;')
    return replace_once(text, "\t}\n}", "\t}\n\tenuma_fxd_report();\n}")


def patch_section(text):
    start = text.index("--- a/bsd/kern/ubc_subr.c\n")
    ends = (text.find(marker, start + 1) for marker in ("\ndiff --git ", "\n--- a/"))
    end = min((offset + 1 for offset in ends if offset >= 0), default=len(text))
    return text[start:end]


def apply_patch(path, source_tree):
    subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1"],
                   input=patch_section(path.read_text()), text=True, cwd=source_tree, check=True)


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "bsd/kern/ubc_subr.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(SOURCE, source)
    for patch in PATCHES:
        apply_patch(patch, source_tree)
    source.write_text(stage(source.read_text()))
    (source.parent / "EnumaFixupReport.inc").write_text(
        stage_report((PACKAGE / "EnumaFixupReport.inc").read_text()))
    shutil.copyfile(PACKAGE / "EnumaFixupDiag.inc", source.parent / "EnumaFixupDiag.inc")
    shutil.copyfile(PACKAGE / "compat/EnumaWeChatTramp4k.h", source.parent / "EnumaWeChatTramp4k.h")
    shutil.copyfile(PACKAGE / "compat/EnumaCs4kCache.h", source.parent / "EnumaCs4kCache.h")
    cwd, argv = kdebug.command(header_dir, source, output / "ubc_subr.o")
    argv.extend(("-D", "XNU_NATIVE_CS_HASH_CACHE=1",
                 "-iquote", str(header_dir / "source/bsd/kern")))
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(argv, cwd=cwd, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
