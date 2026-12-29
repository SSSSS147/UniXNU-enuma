/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * enuma_cam_hook.m — C7 lightweight mediaserverd hook (DYLD_INSERT_LIBRARIES).
 * Remaps the enuma-camerad CMIOExtension device (E0A10001-...-8856) to appear
 * as a built-in front wide camera to Camera.app / AVFCapture on iPadOS 17.7.11 (21H461):
 *   - FigCaptureSourceBackings:
 *       -initWithSourceInfoDictionaries:commonSettings:hevcSettings:h264Settings:
 *       -addSourceInfoDictionaries:
 *       -sourceInfoDictionaries
 *     (remaps DeviceType=@2 Wide & Position=@2 Front, preserving CaptureDeviceID & UniqueID)
 *   - BWFigVideoCaptureDevice:
 *       -isExternalVariant  (returns YES for our deviceID so CMCapture skips missing H9ISP calibration)
 *   - BWFigCaptureDeviceVendor:
 *       -_handleCMIOExtensionDevicesChangedNotification:  (diagnostic hit counter)
 *
 * Note: -_updateCMIOExtensionDevices is objc_direct in 21H461 and not in the ObjC method list.
 * Diagnostic slots reported to EnumaCameraReport (COM4 `cam` r4..r7):
 *   r4: bitmask (0x001=init, 0x002=vendor, 0x004=remap hit, 0x008=changed hit,
 *                0x010=backings hooked, 0x020=changed hooked, 0x040=isExternalVariant hooked,
 *                0x080=backingsInit entered, 0x100=backingsAdd entered,
 *                0x200=backingsInfos entered, 0x400=sharedBackings checked)
 *   r5: remap rewrite hit count
 *   r6: IOServiceOpen("EnumaCamera") return code
 *   r7: vendor class loaded (0/1)
 */
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <mach-o/dyld.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include "EnumaCameraAbi.h"

static NSString *const kEnumaCamDeviceID = @"E0A10001-5A20-4C45-9D11-000000008856";
static NSString *const kEnumaCamLegacyID = @"enuma-front-ov8856";
static NSString *const kEnumaCamName = @"enuma Front Camera";
static const char *const kHookLogPath = "/private/var/log/enuma-cam-hook.log";
static const off_t kHookLogMaxBytes = 4096;

static _Atomic uint32_t gHookStage = 0u;
static _Atomic uint32_t gRemapHits = 0u;
static _Atomic uint32_t gLastOpenRc = 0xFFFFFFFFu;
static _Atomic uint32_t gClassLoaded = 0u;
static _Atomic uint32_t gDumpBudget = 12u;

static _Atomic uint32_t gVendorHooked = 0u;
static _Atomic uint32_t gBackingsHooked = 0u;
static _Atomic uint32_t gVideoDevHooked = 0u;

static void (*gOrigHandleChanged)(id, SEL, id) = NULL;
static id (*gOrigBackingsInit)(id, SEL, NSArray *, NSDictionary *, NSDictionary *, NSDictionary *) = NULL;
static void (*gOrigBackingsAdd)(id, SEL, NSArray *) = NULL;
static NSArray *(*gOrigBackingsInfos)(id, SEL) = NULL;
static BOOL (*gOrigIsExternalVariant)(id, SEL) = NULL;

static void c7_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void c7_logf(const char *fmt, ...)
{
    int fd = open(kHookLogPath, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0644);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size >= kHookLogMaxBytes) {
        close(fd);
        return;
    }
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(buf) ? (size_t)n : (sizeof(buf) - 1u);
        (void)write(fd, buf, len);
        (void)write(fd, "\n", 1u);
    }
    close(fd);
}

static void c7_report_conn(io_connect_t conn, uint32_t slot, uint32_t val)
{
    if (!conn) return;
    const uint64_t in[2] = { slot, val };
    (void)IOConnectCallScalarMethod(conn, EnumaCameraReport, in, 2, NULL, NULL);
}

static void c7_report_all(void)
{
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("EnumaCamera"));
    if (!svc) return;
    io_connect_t conn = 0;
    const kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    atomic_store(&gLastOpenRc, (uint32_t)kr);
    if (kr == KERN_SUCCESS) {
        c7_report_conn(conn, 4u, atomic_load(&gHookStage));
        c7_report_conn(conn, 5u, atomic_load(&gRemapHits));
        c7_report_conn(conn, 6u, (uint32_t)kr);
        c7_report_conn(conn, 7u, atomic_load(&gClassLoaded));
        IOServiceClose(conn);
    }
    IOObjectRelease(svc);
}

static BOOL enuma_is_video_media_type(id mediaType)
{
    if ([mediaType isKindOfClass:[NSString class]]) {
        return [(NSString *)mediaType isEqualToString:@"vide"];
    }
    if ([mediaType isKindOfClass:[NSNumber class]]) {
        return [(NSNumber *)mediaType unsignedIntValue] == 0x76696465u; /* 'vide' */
    }
    return NO;
}

static BOOL enuma_str_matches_camera(id val)
{
    if (![val isKindOfClass:[NSString class]]) {
        return NO;
    }
    NSString *s = (NSString *)val;
    if ([s rangeOfString:kEnumaCamDeviceID options:NSCaseInsensitiveSearch].location != NSNotFound) {
        return YES;
    }
    if ([s rangeOfString:kEnumaCamLegacyID options:NSCaseInsensitiveSearch].location != NSNotFound) {
        return YES;
    }
    if ([s rangeOfString:kEnumaCamName options:NSCaseInsensitiveSearch].location != NSNotFound) {
        return YES;
    }
    return NO;
}

static BOOL enuma_dict_matches_camera(NSDictionary *dict, NSDictionary *attrs)
{
    static NSString *const kIdKeys[] = {
        @"CaptureDeviceID",
        @"UniqueID",
        @"DeviceID",
        @"LocalizedName",
        @"ModelID",
    };
    for (size_t k = 0; k < sizeof(kIdKeys) / sizeof(kIdKeys[0]); ++k) {
        if (enuma_str_matches_camera(attrs[kIdKeys[k]]) ||
            enuma_str_matches_camera(dict[kIdKeys[k]])) {
            return YES;
        }
    }
    id devType = attrs[@"DeviceType"];
    if ([devType isKindOfClass:[NSNumber class]] && [(NSNumber *)devType intValue] == 17) {
        return YES; /* FigCaptureSourceDeviceTypeExternal */
    }
    return NO;
}

static NSArray *enuma_remap_source_infos(NSArray *infos, const char *caller, BOOL *outChanged)
{
    if (outChanged) *outChanged = NO;
    if (![infos isKindOfClass:[NSArray class]] || infos.count == 0) {
        return infos;
    }

    const BOOL doLog = (atomic_load(&gDumpBudget) > 0u);
    if (doLog) {
        atomic_fetch_sub(&gDumpBudget, 1u);
        c7_logf("%s: count=%lu", caller, (unsigned long)infos.count);
    }

    NSMutableArray *result = nil;
    for (NSUInteger i = 0; i < infos.count; ++i) {
        id entry = infos[i];
        if (![entry isKindOfClass:[NSDictionary class]]) {
            if (result) [result addObject:entry];
            continue;
        }
        NSDictionary *dict = (NSDictionary *)entry;
        id mediaType = dict[@"MediaType"];
        id attrsObj = dict[@"Attributes"];
        NSDictionary *attrs = [attrsObj isKindOfClass:[NSDictionary class]] ? (NSDictionary *)attrsObj : nil;

        if (doLog) {
            c7_logf("  [%lu] mt=%s(%s) cid=%s uid=%s name=%s dt=%s pos=%s",
                    (unsigned long)i,
                    mediaType ? class_getName(object_getClass(mediaType)) : "nil",
                    mediaType ? [[mediaType description] UTF8String] : "nil",
                    attrs[@"CaptureDeviceID"] ? [[attrs[@"CaptureDeviceID"] description] UTF8String] : "-",
                    attrs[@"UniqueID"] ? [[attrs[@"UniqueID"] description] UTF8String] : "-",
                    attrs[@"LocalizedName"] ? [[attrs[@"LocalizedName"] description] UTF8String] : "-",
                    attrs[@"DeviceType"] ? [[attrs[@"DeviceType"] description] UTF8String] : "-",
                    attrs[@"Position"] ? [[attrs[@"Position"] description] UTF8String] : "-");
        }

        if (!enuma_is_video_media_type(mediaType) || !attrs) {
            if (result) [result addObject:entry];
            continue;
        }
        if (!enuma_dict_matches_camera(dict, attrs)) {
            if (result) [result addObject:entry];
            continue;
        }
        NSNumber *curType = attrs[@"DeviceType"];
        NSNumber *curPos = attrs[@"Position"];
        if ([curType isKindOfClass:[NSNumber class]] && curType.intValue == 2 &&
            [curPos isKindOfClass:[NSNumber class]] && curPos.intValue == 2) {
            if (result) [result addObject:entry];
            continue;
        }

        if (!result) {
            result = [NSMutableArray arrayWithCapacity:infos.count];
            for (NSUInteger j = 0; j < i; ++j) {
                [result addObject:infos[j]];
            }
        }
        NSMutableDictionary *newAttrs = [attrs mutableCopy];
        newAttrs[@"DeviceType"] = @2; /* BuiltInWideAngleCamera */
        newAttrs[@"Position"] = @2;   /* Front */
        NSMutableDictionary *newDict = [dict mutableCopy];
        newDict[@"Attributes"] = newAttrs;
        [result addObject:newDict];

        atomic_fetch_or(&gHookStage, 0x04u);
        atomic_fetch_add(&gRemapHits, 1u);
        if (outChanged) *outChanged = YES;
        c7_logf("  -> REMAP hit[%lu] dt=%s->2 pos=%s->2",
                (unsigned long)i,
                curType ? [[curType description] UTF8String] : "-",
                curPos ? [[curPos description] UTF8String] : "-");
    }
    return result ? result : infos;
}

static void hook_handleCMIOChanged(id self, SEL _cmd, id note)
{
    const uint32_t prev = atomic_fetch_or(&gHookStage, 0x08u);
    if ((prev & 0x08u) == 0u) {
        c7_logf("handleCMIOChanged fired");
    }
    if (gOrigHandleChanged) {
        gOrigHandleChanged(self, _cmd, note);
    }
    c7_report_all();
}

static id hook_backingsInit(id self, SEL _cmd,
                            NSArray *infos,
                            NSDictionary *commonSettings,
                            NSDictionary *hevcSettings,
                            NSDictionary *h264Settings)
{
    const uint32_t prev = atomic_fetch_or(&gHookStage, 0x80u);
    BOOL changed = NO;
    NSArray *mapped = enuma_remap_source_infos(infos, "backingsInit", &changed);
    id ret = gOrigBackingsInit ? gOrigBackingsInit(self, _cmd, mapped, commonSettings, hevcSettings, h264Settings) : nil;
    if (changed || (prev & 0x80u) == 0u) {
        c7_report_all();
    }
    return ret;
}

static void hook_backingsAdd(id self, SEL _cmd, NSArray *infos)
{
    const uint32_t prev = atomic_fetch_or(&gHookStage, 0x100u);
    BOOL changed = NO;
    NSArray *mapped = enuma_remap_source_infos(infos, "backingsAdd", &changed);
    if (gOrigBackingsAdd) {
        gOrigBackingsAdd(self, _cmd, mapped);
    }
    if (changed || (prev & 0x100u) == 0u) {
        c7_report_all();
    }
}

static NSArray *hook_backingsInfos(id self, SEL _cmd)
{
    const uint32_t prev = atomic_fetch_or(&gHookStage, 0x200u);
    NSArray *orig = gOrigBackingsInfos ? gOrigBackingsInfos(self, _cmd) : nil;
    BOOL changed = NO;
    NSArray *mapped = enuma_remap_source_infos(orig, "backingsInfos", &changed);
    if (changed || (prev & 0x200u) == 0u) {
        c7_report_all();
    }
    return mapped;
}

static BOOL hook_isExternalVariant(id self, SEL _cmd)
{
    if (gOrigIsExternalVariant && gOrigIsExternalVariant(self, _cmd)) {
        return YES;
    }
    Ivar iv = class_getInstanceVariable(object_getClass(self), "_device");
    if (iv) {
        id figDev = object_getIvar(self, iv);
        if (figDev) {
            SEL idSel = sel_registerName("deviceID");
            if ([figDev respondsToSelector:idSel]) {
                id devId = ((id (*)(id, SEL))objc_msgSend)(figDev, idSel);
                if (enuma_str_matches_camera(devId)) {
                    return YES;
                }
            }
        }
    }
    return NO;
}

static void check_existing_shared_backings(Class backingsCls)
{
    SEL sharedSel = sel_registerName("sharedCaptureSourceBackings");
    if (!backingsCls || ![backingsCls respondsToSelector:sharedSel]) {
        return;
    }
    id shared = ((id (*)(id, SEL))objc_msgSend)(backingsCls, sharedSel);
    if (!shared) {
        return;
    }
    atomic_fetch_or(&gHookStage, 0x400u);
    Ivar iv = class_getInstanceVariable(object_getClass(shared), "_sourceInfoDictionaries");
    if (iv) {
        id cur = object_getIvar(shared, iv);
        if ([cur isKindOfClass:[NSArray class]]) {
            BOOL changed = NO;
            NSArray *mapped = enuma_remap_source_infos((NSArray *)cur, "sharedBackingsIvar", &changed);
            if (changed && mapped) {
                object_setIvar(shared, iv, [mapped copy]);
            }
        }
    }
    c7_report_all();
}

static void try_install_hooks(void)
{
    if (!atomic_load(&gVendorHooked)) {
        Class cls = objc_getClass("BWFigCaptureDeviceVendor");
        if (cls) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gVendorHooked, &exp, 1u)) {
                atomic_store(&gClassLoaded, 1u);
                atomic_fetch_or(&gHookStage, 0x02u);
                Method m = class_getInstanceMethod(cls, sel_registerName("_handleCMIOExtensionDevicesChangedNotification:"));
                if (m) {
                    gOrigHandleChanged = (void (*)(id, SEL, id))method_setImplementation(m, (IMP)hook_handleCMIOChanged);
                    atomic_fetch_or(&gHookStage, 0x20u);
                }
                c7_logf("hooked BWFigCaptureDeviceVendor m=%d", m != NULL ? 1 : 0);
            }
        }
    }

    if (!atomic_load(&gBackingsHooked)) {
        Class cls = objc_getClass("FigCaptureSourceBackings");
        if (cls) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gBackingsHooked, &exp, 1u)) {
                int ok = 0;
                Method mInit = class_getInstanceMethod(cls, sel_registerName("initWithSourceInfoDictionaries:commonSettings:hevcSettings:h264Settings:"));
                if (mInit) {
                    gOrigBackingsInit = (id (*)(id, SEL, NSArray *, NSDictionary *, NSDictionary *, NSDictionary *))method_setImplementation(mInit, (IMP)hook_backingsInit);
                    ++ok;
                }
                Method mAdd = class_getInstanceMethod(cls, sel_registerName("addSourceInfoDictionaries:"));
                if (mAdd) {
                    gOrigBackingsAdd = (void (*)(id, SEL, NSArray *))method_setImplementation(mAdd, (IMP)hook_backingsAdd);
                    ++ok;
                }
                Method mInfos = class_getInstanceMethod(cls, sel_registerName("sourceInfoDictionaries"));
                if (mInfos) {
                    gOrigBackingsInfos = (NSArray *(*)(id, SEL))method_setImplementation(mInfos, (IMP)hook_backingsInfos);
                    ++ok;
                }
                if (ok == 3) {
                    atomic_fetch_or(&gHookStage, 0x10u);
                }
                c7_logf("hooked FigCaptureSourceBackings ok=%d/3", ok);
                check_existing_shared_backings(cls);
            }
        }
    }

    if (!atomic_load(&gVideoDevHooked)) {
        Class cls = objc_getClass("BWFigVideoCaptureDevice");
        if (cls) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gVideoDevHooked, &exp, 1u)) {
                Method mExt = class_getInstanceMethod(cls, sel_registerName("isExternalVariant"));
                if (mExt) {
                    gOrigIsExternalVariant = (BOOL (*)(id, SEL))method_setImplementation(mExt, (IMP)hook_isExternalVariant);
                    atomic_fetch_or(&gHookStage, 0x40u);
                }
                c7_logf("hooked BWFigVideoCaptureDevice ext=%d", mExt != NULL ? 1 : 0);
            }
        }
    }
}

static BOOL all_hooks_installed(void)
{
    return atomic_load(&gVendorHooked) &&
           atomic_load(&gBackingsHooked) &&
           atomic_load(&gVideoDevHooked);
}

static void on_dyld_image_added(const struct mach_header *mh, intptr_t slide)
{
    (void)mh;
    (void)slide;
    if (!all_hooks_installed()) {
        try_install_hooks();
    }
}

__attribute__((constructor))
static void enuma_cam_hook_init(void)
{
    atomic_fetch_or(&gHookStage, 0x01u);
    c7_logf("init pid=%d", (int)getpid());
    try_install_hooks();
    if (!all_hooks_installed()) {
        _dyld_register_func_for_add_image(on_dyld_image_added);
    }

    /* Bounded background retry: waits up to 120s for EnumaCamera IOService publication, then exits. */
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        for (int i = 0; i < 60; ++i) {
            if (!all_hooks_installed()) {
                try_install_hooks();
            }
            io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("EnumaCamera"));
            if (svc) {
                io_connect_t conn = 0;
                const kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
                atomic_store(&gLastOpenRc, (uint32_t)kr);
                if (kr == KERN_SUCCESS) {
                    c7_report_conn(conn, 4u, atomic_load(&gHookStage));
                    c7_report_conn(conn, 5u, atomic_load(&gRemapHits));
                    c7_report_conn(conn, 6u, (uint32_t)kr);
                    c7_report_conn(conn, 7u, atomic_load(&gClassLoaded));
                    IOServiceClose(conn);
                    IOObjectRelease(svc);
                    break;
                }
                IOObjectRelease(svc);
            }
            sleep(2);
        }
    });
}
