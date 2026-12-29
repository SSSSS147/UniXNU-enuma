// SPDX-License-Identifier: BSD-2-Clause-Patent
// Real hardware RTC driver for Qualcomm PM8150 SPMI RTC (PPID 0x060) on enuma (SM8250-AC, XNU 10063).
// Hardware RTC is strictly read-only (only SPMI Observer is mapped; CHNLS is never mapped and
// zero PMIC writes are ever issued). Wall-clock offset is persisted as a CRC32-protected 32-byte
// binary record in /private/var/db/unixnu-rtc-offset and automatically tracks NTP / Settings changes.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <sys/fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "EnumaRtcCore.h"
}
#include "EnumaSpmiLock.h"

namespace {

constexpr uint32_t kSpmiCoreMapSize = 0x2000u;
constexpr uint32_t kSpmiCnfgMapSize = 0x1000u;
constexpr uint32_t kSpmiObsPageSize = 0x1000u;
constexpr uint32_t kSpmiCmdOff      = 0x00u;
constexpr uint32_t kSpmiStatusOff   = 0x08u;
constexpr uint32_t kSpmiRdata0Off   = 0x18u;

IOLock *g_spmi_lock = nullptr;
IOLock *g_state_lock = nullptr;
IOLock *g_vfs_lock = nullptr;

IOMemoryDescriptor *g_obs_desc = nullptr;
IOMemoryMap *g_obs_map = nullptr;
volatile uint8_t *g_obs_base = nullptr;
uint32_t g_obs_off = 0u;

bool     g_spmi_ready = false;
int32_t  g_apid = -1;
int32_t  g_ee = -1;
uint8_t  g_ctrl = 0u;
uint32_t g_last_raw = 0u;
int64_t  g_offset = 0;
int      g_has_offset = 0;
uint32_t g_valid = 0u;
uint32_t g_restored = 0u;
uint32_t g_saves = 0u;
uint32_t g_errs = 0u;

uint32_t obs_rd32(volatile uint8_t *base, uint32_t off)
{
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}

uint32_t mmio_rd32(void *ctx, uint32_t off)
{
    auto *base = static_cast<volatile uint8_t *>(ctx);
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}

void mmio_wr32(volatile uint8_t *base, uint32_t off, uint32_t val)
{
    *reinterpret_cast<volatile uint32_t *>(base + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

// Caller must hold g_spmi_lock. Strictly read-only Observer bus transaction.
int spmi_obs_read_byte_locked(void *, uint16_t apid, uint8_t reg, uint8_t *out_val)
{
    if (!g_spmi_ready || g_apid < 0 || !g_obs_base || !out_val)
        return -1;
    if (static_cast<int32_t>(apid) != g_apid)
        return -1;

    const uint32_t cmd = (ENUMA_RTC_SPMI_OP_EXT_READL << 27) | (static_cast<uint32_t>(reg) << 4);
    mmio_wr32(g_obs_base, g_obs_off + kSpmiCmdOff, cmd);
    IODelay(5u);

    for (unsigned i = 0u; i < 200u; ++i) {
        const uint32_t st = obs_rd32(g_obs_base, g_obs_off + kSpmiStatusOff);
        if ((st & 1u) != 0u) {
            if ((st & 0x0Eu) != 0u)
                return -1;
            const uint32_t rdata = obs_rd32(g_obs_base, g_obs_off + kSpmiRdata0Off);
            *out_val = static_cast<uint8_t>(rdata & 0xFFu);
            return 0;
        }
        IODelay(5u);
    }
    return -1;
}

bool init_spmi_rtc()
{
    if (g_spmi_ready)
        return true;

    IOMemoryDescriptor *coreDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_RTC_SPMI_CORE_PHYS, kSpmiCoreMapSize, kIODirectionInOut);
    IOMemoryMap *coreMap = coreDesc ? coreDesc->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (!coreMap) {
        OSSafeReleaseNULL(coreDesc);
        return false;
    }

    IOMemoryDescriptor *cnfgDesc = IOMemoryDescriptor::withPhysicalAddress(
        ENUMA_RTC_SPMI_CNFG_PHYS, kSpmiCnfgMapSize, kIODirectionInOut);
    IOMemoryMap *cnfgMap = cnfgDesc ? cnfgDesc->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;

    void *core_va = reinterpret_cast<void *>(coreMap->getVirtualAddress());
    void *cnfg_va = cnfgMap ? reinterpret_cast<void *>(cnfgMap->getVirtualAddress()) : nullptr;

    uint16_t found_apid = 0u;
    uint8_t found_ee = 0u;
    const int find_rc = enuma_rtc_find_apid(
        mmio_rd32, core_va,
        cnfg_va ? mmio_rd32 : nullptr, cnfg_va,
        ENUMA_RTC_PPID_RTC_RW, &found_apid, &found_ee);

    OSSafeReleaseNULL(cnfgMap);
    OSSafeReleaseNULL(cnfgDesc);
    OSSafeReleaseNULL(coreMap);
    OSSafeReleaseNULL(coreDesc);

    if (find_rc != ENUMA_RTC_OK)
        return false;

    const uint64_t obs_phys = ENUMA_RTC_SPMI_OBSRVR_PHYS +
        static_cast<uint64_t>(found_apid) * ENUMA_RTC_SPMI_OBSRVR_STRIDE;
    const uint64_t obs_page = obs_phys & ~0xFFFULL;
    const uint32_t obs_off = static_cast<uint32_t>(obs_phys - obs_page);

    g_obs_desc = IOMemoryDescriptor::withPhysicalAddress(
        obs_page, kSpmiObsPageSize, kIODirectionInOut);
    g_obs_map = g_obs_desc ? g_obs_desc->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (!g_obs_map) {
        OSSafeReleaseNULL(g_obs_desc);
        return false;
    }

    g_obs_base = reinterpret_cast<volatile uint8_t *>(g_obs_map->getVirtualAddress());
    g_obs_off = obs_off;
    g_apid = static_cast<int32_t>(found_apid);
    g_ee = static_cast<int32_t>(found_ee);
    g_spmi_ready = (g_obs_base != nullptr);
    return g_spmi_ready;
}

int read_counter_safe(uint32_t *out_raw, uint8_t *out_ctrl)
{
    if (!g_spmi_lock || !g_spmi_ready || g_apid < 0)
        return ENUMA_RTC_ERR_NOT_FOUND;

    uint32_t raw = 0u;
    uint8_t ctrl = 0u;

    EnumaSpmiLock bus_lk;
    IOLockLock(g_spmi_lock);
    const int rc = enuma_rtc_read_counter(
        spmi_obs_read_byte_locked, nullptr,
        static_cast<uint16_t>(g_apid), &raw, &ctrl);
    IOLockUnlock(g_spmi_lock);

    if (g_state_lock) {
        IOLockLock(g_state_lock);
        g_ctrl = ctrl;
        if (rc == ENUMA_RTC_OK)
            g_last_raw = raw;
        IOLockUnlock(g_state_lock);
    }

    if (out_ctrl)
        *out_ctrl = ctrl;
    if (rc == ENUMA_RTC_OK && out_raw)
        *out_raw = raw;
    return rc;
}

bool vfs_dir_exists(const char *path)
{
    vfs_context_t ctx = vfs_context_current();
    if (!ctx)
        return false;

    vnode_t vp = NULLVP;
    const errno_t err = vnode_open(path, FREAD | O_NOFOLLOW, 0, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP)
        return false;

    const bool is_dir = (vnode_vtype(vp) == VDIR);
    (void)vnode_close(vp, FREAD, ctx);
    return is_dir;
}

int vfs_read_record(const char *path, uint8_t out_buf[ENUMA_RTC_RECORD_SIZE], size_t *out_len)
{
    if (!path || !out_buf || !out_len)
        return ENUMA_RTC_ERR_PARAM;
    *out_len = 0u;

    vfs_context_t ctx = vfs_context_current();
    if (!ctx)
        return ENUMA_RTC_ERR_IO;

    IOLockLock(g_vfs_lock);
    vnode_t vp = NULLVP;
    errno_t err = vnode_open(path, FREAD | O_NOFOLLOW, 0, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        IOLockUnlock(g_vfs_lock);
        return ENUMA_RTC_ERR_NOT_FOUND;
    }

    int rc = ENUMA_RTC_ERR_IO;
    if (vnode_vtype(vp) == VREG) {
        struct vnode_attr va;
        VATTR_INIT(&va);
        VATTR_WANTED(&va, va_data_size);
        if (vnode_getattr(vp, &va, ctx) == 0 && VATTR_IS_SUPPORTED(&va, va_data_size)) {
            if (va.va_data_size == ENUMA_RTC_RECORD_SIZE) {
                int resid = 0;
                err = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(out_buf),
                              static_cast<int>(ENUMA_RTC_RECORD_SIZE), 0, UIO_SYSSPACE,
                              IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
                if (err == 0 && resid == 0) {
                    *out_len = ENUMA_RTC_RECORD_SIZE;
                    rc = ENUMA_RTC_OK;
                }
            } else if (va.va_data_size == 0u) {
                rc = ENUMA_RTC_ERR_NOT_FOUND;
            }
        }
    }

    (void)vnode_close(vp, FREAD, ctx);
    IOLockUnlock(g_vfs_lock);
    return rc;
}

bool vfs_write_record(const uint8_t buf[ENUMA_RTC_RECORD_SIZE])
{
    if (!buf)
        return false;

    vfs_context_t ctx = vfs_context_current();
    if (!ctx)
        return false;

    IOLockLock(g_vfs_lock);
    vnode_t vp = NULLVP;
    const errno_t open_err = vnode_open(
        ENUMA_RTC_OFFSET_PATH, FWRITE | O_CREAT | O_TRUNC | O_NOFOLLOW,
        S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH, 0, &vp, ctx);
    if (open_err != 0 || vp == NULLVP) {
        IOLockUnlock(g_vfs_lock);
        return false;
    }

    bool ok = false;
    if (vnode_vtype(vp) == VREG) {
        int resid = 0;
        const errno_t wr_err = vn_rdwr(
            UIO_WRITE, vp, reinterpret_cast<caddr_t>(const_cast<uint8_t *>(buf)),
            static_cast<int>(ENUMA_RTC_RECORD_SIZE), 0, UIO_SYSSPACE,
            IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
        if (wr_err == 0 && resid == 0) {
            // Non-compound vnode_open may leave old size if O_TRUNC is deferred; clamp explicitly.
            struct vnode_attr va;
            VATTR_INIT(&va);
            VATTR_SET(&va, va_data_size, static_cast<uint64_t>(ENUMA_RTC_RECORD_SIZE));
            (void)vnode_setattr(vp, &va, ctx);
            if (VNOP_FSYNC(vp, MNT_WAIT, ctx) == 0)
                ok = true;
        }
    }

    (void)vnode_close(vp, FWRITE, ctx);
    IOLockUnlock(g_vfs_lock);
    return ok;
}

void enuma_rtc_worker(void *, wait_result_t)
{
    // Phase A: wait for strictly read-only SPMI Observer, clean boot_raw, and /private/var/db.
    uint32_t boot_raw = 0u;
    uint8_t boot_ctrl = 0u;
    for (;;) {
        if (!g_spmi_ready)
            (void)init_spmi_rtc();

        const int rd_rc = read_counter_safe(&boot_raw, &boot_ctrl);
        if (rd_rc == ENUMA_RTC_OK && vfs_dir_exists("/private/var/db"))
            break;

        IOSleep(1000u);
    }

    printf("enuma rtc: ready apid=%d ee=%d ctrl=0x%02x boot_raw=%u\n",
           g_apid, g_ee, boot_ctrl, boot_raw);

    // Phase B: attempt to restore wall clock from /private/var/db/unixnu-rtc-offset.
    uint8_t rec_buf[ENUMA_RTC_RECORD_SIZE] = {};
    size_t rec_len = 0u;
    const int rd_file_rc = vfs_read_record(ENUMA_RTC_OFFSET_PATH, rec_buf, &rec_len);
    if (rd_file_rc == ENUMA_RTC_OK && rec_len == ENUMA_RTC_RECORD_SIZE) {
        int64_t wall_sec = 0;
        int64_t restored_off = 0;
        const int rest_rc = enuma_rtc_compute_restore(rec_buf, boot_raw, &wall_sec, &restored_off);
        if (rest_rc == ENUMA_RTC_OK) {
            IOLockLock(g_state_lock);
            g_offset = restored_off;
            g_has_offset = 1;
            g_valid = 1u;
            g_restored = 1u;
            IOLockUnlock(g_state_lock);

            clock_set_calendar_microtime(static_cast<clock_sec_t>(wall_sec), 0u);
            printf("enuma rtc: restored wall=%lld off=%lld boot_raw=%u\n",
                   static_cast<long long>(wall_sec),
                   static_cast<long long>(restored_off),
                   boot_raw);
        } else if (rest_rc == ENUMA_RTC_ERR_COUNTER_RESET) {
            printf("enuma rtc: counter reset detected (boot_raw=%u), discarding stale offset\n",
                   boot_raw);
        } else {
            IOLockLock(g_state_lock);
            ++g_errs;
            IOLockUnlock(g_state_lock);
            printf("enuma rtc: rejected saved offset record (rc=%d)\n", rest_rc);
        }
    } else if (rd_file_rc != ENUMA_RTC_ERR_NOT_FOUND) {
        IOLockLock(g_state_lock);
        ++g_errs;
        IOLockUnlock(g_state_lock);
        printf("enuma rtc: failed reading offset file (rc=%d len=%zu)\n", rd_file_rc, rec_len);
    }

    // Phase C: poll every 2s before initial offset sync, 15s once synced to cut idle wakeups.
    for (;;) {
        IOLockLock(g_state_lock);
        const uint32_t sleep_ms = g_has_offset ? 15000u : 2000u;
        IOLockUnlock(g_state_lock);
        IOSleep(sleep_ms);

        uint32_t cur_raw = 0u;
        if (read_counter_safe(&cur_raw, nullptr) != ENUMA_RTC_OK) {
            IOLockLock(g_state_lock);
            ++g_errs;
            IOLockUnlock(g_state_lock);
            continue;
        }

        clock_sec_t sec = 0u;
        clock_usec_t usec = 0u;
        clock_get_calendar_microtime(&sec, &usec);
        const int64_t cur_wall = static_cast<int64_t>(sec);

        IOLockLock(g_state_lock);
        const int has_off = g_has_offset;
        const int64_t cur_off = g_offset;
        IOLockUnlock(g_state_lock);

        int64_t new_off = 0;
        if (enuma_rtc_should_save(has_off, cur_off, cur_raw, cur_wall, &new_off) == 1) {
            uint8_t save_buf[ENUMA_RTC_RECORD_SIZE] = {};
            if (enuma_rtc_record_encode(cur_raw, new_off, save_buf) == ENUMA_RTC_OK &&
                vfs_write_record(save_buf)) {
                IOLockLock(g_state_lock);
                g_offset = new_off;
                g_has_offset = 1;
                g_valid = 1u;
                ++g_saves;
                const uint32_t saves = g_saves;
                IOLockUnlock(g_state_lock);

                printf("enuma rtc: saved wall=%lld raw=%u off=%lld saves=%u\n",
                       static_cast<long long>(cur_wall), cur_raw,
                       static_cast<long long>(new_off), saves);
            } else {
                IOLockLock(g_state_lock);
                ++g_errs;
                IOLockUnlock(g_state_lock);
            }
        }
    }
}

}  // namespace

class EnumaPmicRtc : public IOService {
    OSDeclareDefaultStructors(EnumaPmicRtc)

public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
};

OSDefineMetaClassAndStructors(EnumaPmicRtc, IOService)

bool EnumaPmicRtc::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;

    setProperty("IORTCReadOnly", kOSBooleanTrue);
    publishResource("IORTC", this);
    return true;
}

void EnumaPmicRtc::stop(IOService *provider)
{
    IOService::stop(provider);
}

extern "C" void enuma_rtc_get_telemetry(struct enuma_rtc_telemetry *out)
{
    if (!out)
        return;

    uint32_t live_raw = 0u;
    if (g_spmi_ready && g_apid >= 0)
        (void)read_counter_safe(&live_raw, nullptr);

    if (g_state_lock)
        IOLockLock(g_state_lock);
    out->restored = g_restored;
    out->saves = g_saves;
    out->errs = g_errs;
    out->raw = g_last_raw;
    out->offset = g_offset;
    out->valid = g_valid;
    out->apid = (g_apid >= 0) ? static_cast<uint32_t>(g_apid) : 0xFFFFFFFFu;
    if (g_state_lock)
        IOLockUnlock(g_state_lock);
}

// Legacy Wave-8/13 compatibility entrypoints used by EnumaUsbCdc.cpp.
extern "C" int enuma_rtc_get_utc(long *out_secs)
{
    if (!out_secs || !g_spmi_ready || g_apid < 0)
        return 0;

    uint32_t raw = 0u;
    if (read_counter_safe(&raw, nullptr) != ENUMA_RTC_OK)
        return 0;

    if (g_state_lock)
        IOLockLock(g_state_lock);
    const int64_t off = g_offset;
    if (g_state_lock)
        IOLockUnlock(g_state_lock);

    *out_secs = static_cast<long>(static_cast<int64_t>(raw) + off);
    return 1;
}

extern "C" int enuma_rtc_set_utc(long new_secs)
{
    if (!g_spmi_ready || g_apid < 0)
        return 0;

    uint32_t raw = 0u;
    if (read_counter_safe(&raw, nullptr) != ENUMA_RTC_OK)
        return 0;

    const int64_t wall = static_cast<int64_t>(new_secs);
    const int64_t new_off = wall - static_cast<int64_t>(raw);
    if (wall >= ENUMA_RTC_WALL_MIN_SEC && wall <= ENUMA_RTC_WALL_MAX_SEC)
        clock_set_calendar_microtime(static_cast<clock_sec_t>(wall), 0u);

    uint8_t save_buf[ENUMA_RTC_RECORD_SIZE] = {};
    const bool write_ok = g_vfs_lock &&
                          (wall >= ENUMA_RTC_WALL_MIN_SEC && wall <= ENUMA_RTC_WALL_MAX_SEC) &&
                          (enuma_rtc_record_encode(raw, new_off, save_buf) == ENUMA_RTC_OK) &&
                          vfs_write_record(save_buf);

    if (g_state_lock)
        IOLockLock(g_state_lock);
    g_offset = new_off;
    g_has_offset = 1;
    g_valid = (wall >= ENUMA_RTC_WALL_MIN_SEC && wall <= ENUMA_RTC_WALL_MAX_SEC) ? 1u : 0u;
    if (write_ok)
        ++g_saves;
    else
        ++g_errs;
    if (g_state_lock)
        IOLockUnlock(g_state_lock);

    return 1;
}

extern "C" void enuma_rtc_get_diag(struct enuma_rtc_diag_snap *out)
{
    if (!out)
        return;

    struct enuma_rtc_telemetry tel = {};
    enuma_rtc_get_telemetry(&tel);

    if (g_state_lock)
        IOLockLock(g_state_lock);
    const uint32_t ctrl = g_ctrl;
    if (g_state_lock)
        IOLockUnlock(g_state_lock);

    out->apid = g_apid;
    out->ee = g_ee;
    out->ctrl = ctrl;
    out->raw = tel.raw;
    out->offset = tel.offset;
    out->wall = static_cast<int64_t>(tel.raw) + tel.offset;
    out->restored = tel.restored;
    out->saves = tel.saves;
    out->errs = tel.errs;
}

extern "C" void enuma_rtc_start(void)
{
    static bool started = false;
    if (started)
        return;
    started = true;

    g_spmi_lock = IOLockAlloc();
    g_state_lock = IOLockAlloc();
    g_vfs_lock = IOLockAlloc();
    if (!g_spmi_lock || !g_state_lock || !g_vfs_lock) {
        printf("enuma rtc: IOLockAlloc failed\n");
        return;
    }

    (void)init_spmi_rtc();

    thread_t th = THREAD_NULL;
    if (kernel_thread_start(enuma_rtc_worker, nullptr, &th) == KERN_SUCCESS && th)
        thread_deallocate(th);

    IOService *provider = IOService::getResourceService();
    if (provider) {
        EnumaPmicRtc *rtc = OSTypeAlloc(EnumaPmicRtc);
        if (rtc && rtc->init() && rtc->attach(provider) && rtc->start(provider)) {
            rtc->registerService();
        } else {
            if (rtc)
                rtc->detach(provider);
            OSSafeReleaseNULL(rtc);
        }
    }
}
