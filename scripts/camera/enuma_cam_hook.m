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
#include <pthread.h>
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
static NSString *const kEnumaBackDeviceID = @"E0A10001-5A20-4C45-9D11-0000000050C4";
static NSString *const kEnumaBackLegacyID = @"enuma-back-ov50c40";
static NSString *const kEnumaBackName = @"enuma Back Camera";
static const char *const kHookLogPath = "/private/var/log/enuma-cam-hook.log";
static const off_t kHookLogMaxBytes = 4096;

static _Atomic uint32_t gHookStage = 0u;
static _Atomic uint32_t gRemapHits = 0u;
static _Atomic uint32_t gLastOpenRc = 0xFFFFFFFFu;
static _Atomic uint32_t gClassLoaded = 0u;
static _Atomic uint32_t gDiagSummary = 0u; /* r6: count|str|num|vid|attrs|dt17|idMatch */
static _Atomic uint32_t gDiagEntries = 0u; /* r7: 4x8b (dt<<3 | pos<<1 | isVid), or call counts if r6==0 */
static _Atomic uint32_t gCallsInit = 0u;
static _Atomic uint32_t gCallsAdd = 0u;
static _Atomic uint32_t gCallsInfos = 0u;
static _Atomic uint32_t gCallsShared = 0u;
static _Atomic uint32_t gParsedDiag[4] = {}; /* p0..3 reported via EnumaCameraReport slots 8..11 */
static _Atomic uint32_t gDumpBudget = 12u;
static _Atomic uint32_t gVendorInitHooked = 0u;
static _Atomic uint32_t gVendorKickDone = 0u;
static pthread_mutex_t gReportLock = PTHREAD_MUTEX_INITIALIZER;
static io_connect_t gReportConn = 0;

static _Atomic uint32_t gVendorHooked = 0u;
static _Atomic uint32_t gBackingsHooked = 0u;
static _Atomic uint32_t gVideoDevHooked = 0u;
static _Atomic uint32_t gParsedCfgHooked = 0u;
static _Atomic uint32_t gFmtHooked = 0u;
static _Atomic uint32_t gGraphHooked = 0u;
static _Atomic uint32_t gSrcNodeHooked = 0u;
static _Atomic uint32_t gStreamHooked = 0u;

static void (*gOrigHandleChanged)(id, SEL, id) = NULL;
static id (*gOrigVendorInit)(id, SEL, void *, void *, id) = NULL;
static id (*gOrigCopyDeviceWithID)(id, SEL, id, int, BOOL, int *) = NULL;
static id (*gOrigCopyStreamsWithPos)(id, SEL, id, id, BOOL, id, BOOL, int *) = NULL;
static id (*gOrigCopyStreamsWithUIDs)(id, SEL, id, id, int *) = NULL;
static BOOL (*gOrigGraphCommit)(id, SEL, long long, NSError **) = NULL;
static BOOL (*gOrigGraphStart)(id, SEL, NSError **) = NULL;
static BOOL (*gOrigSrcNodeStart)(id, SEL, NSError **) = NULL;
static int (*gOrigSrcNodeConfigure)(id, SEL, id) = NULL;
static int (*gOrigStreamSetFmt)(id, SEL, int) = NULL;
static id (*gOrigParsedCfgInit)(id, SEL, id, BOOL, id) = NULL;
static id (*gOrigBackingsInit)(id, SEL, NSArray *, NSDictionary *, NSDictionary *, NSDictionary *) = NULL;
static void (*gOrigBackingsAdd)(id, SEL, NSArray *) = NULL;
static void (*gOrigBackingsUpdate)(id, SEL, NSDictionary *) = NULL;
static NSArray *(*gOrigBackingsInfos)(id, SEL) = NULL;
static BOOL (*gOrigIsExternalVariant)(id, SEL) = NULL;
static NSArray *(*gOrigSessionPresets)(id, SEL) = NULL;
static BOOL (*gOrigCapturesStills)(id, SEL) = NULL;
static BOOL (*gOrigIsDefaultActive)(id, SEL) = NULL;
static void *(*gOrigCopyXPCEncoding)(id, SEL) = NULL;

static NSArray *enuma_default_session_presets(void);
static Ivar enuma_find_format_dict_ivar(id fmt);
static BOOL enuma_enrich_single_format(id fmt, BOOL setDefault);
static BOOL enuma_enrich_format_dicts(NSArray *formats);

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
    pthread_mutex_lock(&gReportLock);
    if (!gReportConn) {
        io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("EnumaCamera"));
        if (svc) {
            io_connect_t conn = 0;
            const kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
            atomic_store(&gLastOpenRc, (uint32_t)kr);
            if (kr == KERN_SUCCESS) {
                gReportConn = conn;
            }
            IOObjectRelease(svc);
        }
    }
    if (gReportConn) {
        const uint32_t sum = atomic_load(&gDiagSummary);
        uint32_t r7 = atomic_load(&gDiagEntries);
        if (sum == 0u) {
            uint32_t ci = atomic_load(&gCallsInit); if (ci > 255u) ci = 255u;
            uint32_t ca = atomic_load(&gCallsAdd); if (ca > 255u) ca = 255u;
            uint32_t cf = atomic_load(&gCallsInfos); if (cf > 255u) cf = 255u;
            uint32_t cs = atomic_load(&gCallsShared); if (cs > 255u) cs = 255u;
            r7 = (ci << 24) | (ca << 16) | (cf << 8) | cs;
        }
        c7_report_conn(gReportConn, 4u, atomic_load(&gHookStage));
        c7_report_conn(gReportConn, 5u, atomic_load(&gRemapHits));
        c7_report_conn(gReportConn, 6u, sum);
        c7_report_conn(gReportConn, 7u, r7);
        for (uint32_t i = 0; i < 4u; ++i) {
            c7_report_conn(gReportConn, 8u + i, atomic_load(&gParsedDiag[i]));
        }
    }
    pthread_mutex_unlock(&gReportLock);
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

static BOOL enuma_str_matches_back(id val)
{
    if (![val isKindOfClass:[NSString class]]) return NO;
    NSString *s = (NSString *)val;
    return ([s rangeOfString:kEnumaBackDeviceID options:NSCaseInsensitiveSearch].location != NSNotFound) ||
           ([s rangeOfString:kEnumaBackLegacyID options:NSCaseInsensitiveSearch].location != NSNotFound) ||
           ([s rangeOfString:kEnumaBackName options:NSCaseInsensitiveSearch].location != NSNotFound) ||
           ([s rangeOfString:@"50C4" options:NSCaseInsensitiveSearch].location != NSNotFound);
}

static BOOL enuma_str_matches_front(id val)
{
    if (![val isKindOfClass:[NSString class]]) return NO;
    NSString *s = (NSString *)val;
    return ([s rangeOfString:kEnumaCamDeviceID options:NSCaseInsensitiveSearch].location != NSNotFound) ||
           ([s rangeOfString:kEnumaCamLegacyID options:NSCaseInsensitiveSearch].location != NSNotFound) ||
           ([s rangeOfString:kEnumaCamName options:NSCaseInsensitiveSearch].location != NSNotFound) ||
           ([s rangeOfString:@"8856" options:NSCaseInsensitiveSearch].location != NSNotFound);
}

static BOOL enuma_str_matches_camera(id val)
{
    return enuma_str_matches_back(val) || enuma_str_matches_front(val);
}

static int enuma_dict_target_position(NSDictionary *dict, NSDictionary *attrs)
{
    static NSString *const kIdKeys[] = {
        @"CaptureDeviceID",
        @"UniqueID",
        @"DeviceID",
        @"LocalizedName",
        @"ModelID",
    };
    for (size_t k = 0; k < sizeof(kIdKeys) / sizeof(kIdKeys[0]); ++k) {
        if (enuma_str_matches_back(attrs[kIdKeys[k]]) || enuma_str_matches_back(dict[kIdKeys[k]])) {
            return 1; /* Back (OV50C40) */
        }
        if (enuma_str_matches_front(attrs[kIdKeys[k]]) || enuma_str_matches_front(dict[kIdKeys[k]])) {
            return 2; /* Front (OV8856) */
        }
    }
    return 1; /* Fallback to Back for legacy unnamed external entries */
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
    if ([devType isKindOfClass:[NSNumber class]]) {
        int v = [(NSNumber *)devType intValue];
        if (v == 15 || v == 16) {
            return YES; /* 21H461: 15=External, 16=Continuity (17=WideMetadata) */
        }
    }
    return NO;
}

enum {
    kEnumaPixFmt420v = 0x34323076u, /* '420v' */
    kEnumaPixFmt420f = 0x34323066u, /* '420f' */
};

static BOOL enuma_formats_need_420f_pairing(NSArray *formats)
{
    if (![formats isKindOfClass:[NSArray class]] || formats.count == 0) return NO;
    SEL fmtSel = sel_registerName("format");
    for (NSUInteger k = 0; k < formats.count; ++k) {
        id f = formats[k];
        if (![f respondsToSelector:fmtSel]) continue;
        uint32_t pix = ((uint32_t (*)(id, SEL))objc_msgSend)(f, fmtSel);
        if (pix == kEnumaPixFmt420v) {
            BOOL nextIs420f = NO;
            if (k + 1 < formats.count && [formats[k + 1] respondsToSelector:fmtSel]) {
                nextIs420f = (((uint32_t (*)(id, SEL))objc_msgSend)(formats[k + 1], fmtSel) == kEnumaPixFmt420f);
            }
            if (!nextIs420f) return YES;
            ++k;
        }
    }
    return NO;
}

static NSArray *enuma_pair_420f_formats(NSArray *formats)
{
    if (!enuma_formats_need_420f_pairing(formats)) return formats;
    SEL fmtSel = sel_registerName("format");
    SEL copySel = sel_registerName("copyWithNewPixelFormat:");
    NSMutableArray *out = [NSMutableArray arrayWithCapacity:formats.count * 2];
    for (NSUInteger k = 0; k < formats.count; ++k) {
        id f = formats[k];
        [out addObject:f];
        if ([f respondsToSelector:fmtSel] && [f respondsToSelector:copySel]) {
            uint32_t pix = ((uint32_t (*)(id, SEL))objc_msgSend)(f, fmtSel);
            if (pix == kEnumaPixFmt420v) {
                BOOL nextIs420f = NO;
                if (k + 1 < formats.count && [formats[k + 1] respondsToSelector:fmtSel]) {
                    nextIs420f = (((uint32_t (*)(id, SEL))objc_msgSend)(formats[k + 1], fmtSel) == kEnumaPixFmt420f);
                }
                if (!nextIs420f) {
                    /* copyWithNewPixelFormat: returns +1; transfer ownership via CFBridgingRelease. */
                    id twin = CFBridgingRelease(((void *(*)(id, SEL, uint32_t))objc_msgSend)(f, copySel, kEnumaPixFmt420f));
                    if (twin) [out addObject:twin];
                }
            }
        }
    }
    return [out copy];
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

    uint32_t nStr = 0u, nNum = 0u, nVid = 0u, nAttrs = 0u, nDt17 = 0u, nId = 0u;
    uint32_t packedEntries = 0u;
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
        const BOOL isStr = [mediaType isKindOfClass:[NSString class]];
        const BOOL isNum = [mediaType isKindOfClass:[NSNumber class]];
        const BOOL isVid = enuma_is_video_media_type(mediaType);
        const BOOL idMatch = attrs ? enuma_dict_matches_camera(dict, attrs) : NO;
        if (isStr && nStr < 15u) nStr++;
        if (isNum && nNum < 15u) nNum++;
        if (isVid && nVid < 15u) nVid++;
        if (attrs && nAttrs < 15u) nAttrs++;
        id dtObj = attrs ? attrs[@"DeviceType"] : nil;
        id posObj = attrs ? attrs[@"Position"] : nil;
        if ([dtObj isKindOfClass:[NSNumber class]]) {
            int dtv = [(NSNumber *)dtObj intValue];
            if ((dtv == 15 || dtv == 16) && nDt17 < 15u) nDt17++;
        }
        if (idMatch && nId < 15u) nId++;
        if (i < 4u) {
            uint32_t dtCode = 0x1Eu;
            if (!attrs) {
                dtCode = 0x1Fu;
            } else if ([dtObj isKindOfClass:[NSNumber class]]) {
                int v = [(NSNumber *)dtObj intValue];
                dtCode = (v >= 0 && v < 30) ? (uint32_t)v : 0x1Du;
            }
            uint32_t posCode = 0u;
            if ([posObj isKindOfClass:[NSNumber class]]) {
                int pv = [(NSNumber *)posObj intValue];
                posCode = (pv >= 0 && pv <= 3) ? (uint32_t)pv : 3u;
            }
            packedEntries |= (((dtCode & 0x1Fu) << 3) | ((posCode & 0x3u) << 1) | (isVid ? 1u : 0u)) << (i * 8u);
        }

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
        if (attrs[@"DeviceType"] == nil) {
            /* preserve */
        }
        NSArray *origFmts = [dict[@"Formats"] isKindOfClass:[NSArray class]] ? (NSArray *)dict[@"Formats"] : nil;
        const BOOL enriched = origFmts ? enuma_enrich_format_dicts(origFmts) : NO;
        {
            uint32_t fcnt = origFmts ? (uint32_t)(origFmts.count > 255u ? 255u : origFmts.count) : 0u;
            uint32_t fflags = 0u;
            if (dict[@"DefaultActiveFormat"] != nil) fflags |= (1u << 10);
            if (enriched) fflags |= (1u << 11);
            if (origFmts && origFmts.count > 0) {
                id f0 = origFmts[0];
                Ivar fdIv = enuma_find_format_dict_ivar(f0);
                if (fdIv) {
                    void *fdPtr = *(void **)((char *)(__bridge void *)f0 + ivar_getOffset(fdIv));
                    id fdObj = (__bridge id)fdPtr;
                    if ([fdObj isKindOfClass:[NSDictionary class]]) {
                        NSDictionary *fd = (NSDictionary *)fdObj;
                        id pr = fd[@"AVCaptureSessionPresets"];
                        if ([pr isKindOfClass:[NSArray class]] && [(NSArray *)pr containsObject:@"AVCaptureSessionPresetPhoto"]) {
                            fflags |= (1u << 8);
                        }
                        id daf = fd[@"DefaultActiveFormat"];
                        if ([daf isKindOfClass:[NSNumber class]] && [(NSNumber *)daf boolValue]) {
                            fflags |= (1u << 9);
                        }
                    }
                }
            }
            id stAttr = attrs[@"SourceType"];
            if ([stAttr isKindOfClass:[NSNumber class]]) {
                fflags |= (((uint32_t)[(NSNumber *)stAttr intValue] & 0xFu) << 12);
            }
            uint32_t ci4 = (atomic_load(&gCallsInfos) & 0xFu) << 28;
            atomic_store(&gParsedDiag[2], ci4 | (fcnt & 0xFFu) | (fflags & 0x0FFFFF00u));
        }
        const int targetPos = enuma_dict_target_position(dict, attrs);
        const BOOL needPair = origFmts ? enuma_formats_need_420f_pairing(origFmts) : NO;
        if ([curType isKindOfClass:[NSNumber class]] && curType.intValue == 2 &&
            [curPos isKindOfClass:[NSNumber class]] && curPos.intValue == targetPos &&
            !needPair && !enriched) {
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
        newAttrs[@"Position"] = @(targetPos); /* 1=Back (OV50C40), 2=Front (OV8856) */
        if (newAttrs[@"SourceType"] == nil) {
            newAttrs[@"SourceType"] = @1; /* kFigCaptureSourceType_Camera */
        }
        if (newAttrs[@"Hidden"] == nil) {
            newAttrs[@"Hidden"] = @NO;
        }
        if (newAttrs[@"HEIF"] == nil) {
            newAttrs[@"HEIF"] = @YES;
        }
        if (newAttrs[@"HEVC"] == nil) {
            newAttrs[@"HEVC"] = @YES;
        }
        NSMutableDictionary *newDict = [dict mutableCopy];
        newDict[@"Attributes"] = newAttrs;
        if (needPair) {
            NSArray *pairedFmts = enuma_pair_420f_formats(origFmts);
            if (pairedFmts && pairedFmts != origFmts) {
                newDict[@"Formats"] = pairedFmts;
            }
        }
        [result addObject:newDict];

        atomic_fetch_or(&gHookStage, 0x04u);
        atomic_fetch_add(&gRemapHits, 1u);
        if (outChanged) *outChanged = YES;
        c7_logf("  -> REMAP hit[%lu] dt=%s->2 pos=%s->1",
                (unsigned long)i,
                curType ? [[curType description] UTF8String] : "-",
                curPos ? [[curPos description] UTF8String] : "-");
    }
    const uint32_t cnt = (infos.count > 255u) ? 255u : (uint32_t)infos.count;
    const uint32_t summary = cnt | (nStr << 8) | (nNum << 12) | (nVid << 16) |
                             (nAttrs << 20) | (nDt17 << 24) | (nId << 28);
    const uint32_t prevSum = atomic_load(&gDiagSummary);
    if (prevSum == 0u || (summary & 0xFFu) > (prevSum & 0xFFu) || nDt17 > 0u || nId > 0u) {
        atomic_store(&gDiagSummary, summary);
        atomic_store(&gDiagEntries, packedEntries);
        if (outChanged && summary != prevSum) {
            *outChanged = YES;
        }
    }
    return result ? result : infos;
}

static int enuma_stub_default_device_create(void *allocator, void *options, void **outDevice)
{
    (void)allocator;
    (void)options;
    if (outDevice) *outDevice = NULL;
    return -12780; /* kFigCaptureDeviceError_NoSuchDevice */
}

static id hook_vendorInit(id self, SEL _cmd, void *defaultCreateFn, void *cmioExtCreateFn, id cmioSession)
{
    const BOOL fakedDefault = (defaultCreateFn == NULL && cmioExtCreateFn != NULL && cmioSession != nil);
    void *passDefault = fakedDefault ? (void *)&enuma_stub_default_device_create : defaultCreateFn;
    id ret = gOrigVendorInit ? gOrigVendorInit(self, _cmd, passDefault, cmioExtCreateFn, cmioSession) : nil;
    if (ret && fakedDefault) {
        /* Restore NULL so BWFigCaptureDeviceVendor matches Apple's pure-external virtualization path. */
        Ivar iv = class_getInstanceVariable(object_getClass(ret), "_defaultDeviceCreateFunction");
        if (iv) {
            *(void **)((char *)(__bridge void *)ret + ivar_getOffset(iv)) = NULL;
        }
        atomic_fetch_or(&gHookStage, 0x800u);
        c7_logf("vendorInit bypassed nil defaultCreateFn -> ret=%p", (__bridge void *)ret);
        c7_report_all();
    }
    return ret;
}

static id hook_copyDeviceWithID(id self, SEL _cmd, id deviceID, int clientID, BOOL inform, int *errOut)
{
    const BOOL match = enuma_str_matches_camera(deviceID);
    uint32_t prev = 0u;
    if (match) {
        prev = atomic_fetch_or(&gHookStage, 0x1000u);
        atomic_fetch_or(&gParsedDiag[3], (1u << 16));
    }
    id ret = gOrigCopyDeviceWithID ? gOrigCopyDeviceWithID(self, _cmd, deviceID, clientID, inform, errOut) : nil;
    if (match) {
        if (ret) {
            prev |= atomic_fetch_or(&gHookStage, 0x4000u);
            atomic_fetch_or(&gParsedDiag[3], (1u << 17));
        } else {
            int err = errOut ? *errOut : -1;
            uint32_t cur = atomic_load(&gParsedDiag[3]);
            atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)err & 0xFFFFu));
            c7_logf("copyDeviceWithID nil err=%d", err);
        }
        if ((prev & 0x5000u) != 0x5000u) {
            c7_report_all();
        }
    }
    return ret;
}

static id hook_copyStreamsWithUIDs(id self, SEL _cmd, id uids, id device, int *errOut)
{
    BOOL isOurs = NO;
    if (device) {
        SEL idSel = sel_registerName("deviceID");
        if ([device respondsToSelector:idSel]) {
            id devId = ((id (*)(id, SEL))objc_msgSend)(device, idSel);
            isOurs = enuma_str_matches_camera(devId);
        }
    }
    if (isOurs) {
        atomic_fetch_or(&gParsedDiag[3], (1u << 18));
    }
    id ret = gOrigCopyStreamsWithUIDs ? gOrigCopyStreamsWithUIDs(self, _cmd, uids, device, errOut) : nil;
    if (isOurs) {
        if ([ret isKindOfClass:[NSArray class]] && [(NSArray *)ret count] > 0) {
            atomic_fetch_or(&gParsedDiag[3], (1u << 19));
        } else if (errOut && *errOut != 0) {
            uint32_t cur = atomic_load(&gParsedDiag[3]);
            atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)(*errOut) & 0xFFFFu));
        }
        c7_report_all();
    }
    return ret;
}

static BOOL hook_graphCommit(id self, SEL _cmd, long long cfgID, NSError **errOut)
{
    atomic_fetch_or(&gParsedDiag[3], (1u << 20));
    BOOL ok = gOrigGraphCommit ? gOrigGraphCommit(self, _cmd, cfgID, errOut) : NO;
    if (ok) {
        atomic_fetch_or(&gParsedDiag[3], (1u << 21));
    } else if (errOut && *errOut) {
        uint32_t cur = atomic_load(&gParsedDiag[3]);
        atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)(*errOut).code & 0xFFFFu));
    }
    c7_report_all();
    return ok;
}

static BOOL hook_graphStart(id self, SEL _cmd, NSError **errOut)
{
    atomic_fetch_or(&gParsedDiag[3], (1u << 22));
    BOOL ok = gOrigGraphStart ? gOrigGraphStart(self, _cmd, errOut) : NO;
    if (ok) {
        atomic_fetch_or(&gParsedDiag[3], (1u << 23));
    } else if (errOut && *errOut) {
        uint32_t cur = atomic_load(&gParsedDiag[3]);
        atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)(*errOut).code & 0xFFFFu));
    }
    c7_report_all();
    return ok;
}

static int hook_srcNodeConfigure(id self, SEL _cmd, id cfg)
{
    atomic_fetch_or(&gParsedDiag[3], (1u << 26));
    int rc = gOrigSrcNodeConfigure ? gOrigSrcNodeConfigure(self, _cmd, cfg) : -1;
    if (rc == 0) {
        atomic_fetch_or(&gParsedDiag[3], (1u << 27));
    } else {
        uint32_t cur = atomic_load(&gParsedDiag[3]);
        atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)rc & 0xFFFFu));
    }
    c7_report_all();
    return rc;
}

static int hook_streamSetActiveFmt(id self, SEL _cmd, int idx)
{
    atomic_fetch_or(&gParsedDiag[3], (1u << 28));
    int rc = gOrigStreamSetFmt ? gOrigStreamSetFmt(self, _cmd, idx) : -1;
    if (rc == 0) {
        atomic_fetch_or(&gParsedDiag[3], (1u << 29));
    } else {
        uint32_t cur = atomic_load(&gParsedDiag[3]);
        atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)rc & 0xFFFFu));
    }
    c7_report_all();
    return rc;
}

static BOOL hook_srcNodeStart(id self, SEL _cmd, NSError **errOut)
{
    atomic_fetch_or(&gParsedDiag[3], (1u << 24));
    BOOL ok = gOrigSrcNodeStart ? gOrigSrcNodeStart(self, _cmd, errOut) : NO;
    if (ok) {
        atomic_fetch_or(&gParsedDiag[3], (1u << 25));
    } else if (errOut && *errOut) {
        uint32_t cur = atomic_load(&gParsedDiag[3]);
        atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)(*errOut).code & 0xFFFFu));
    }
    c7_report_all();
    return ok;
}

static id hook_copyStreamsWithPositions(id self, SEL _cmd, id positions, id deviceTypes, BOOL allowLoss, id device, BOOL reqCtrl, int *errOut)
{
    BOOL isOurs = NO;
    if (device) {
        SEL idSel = sel_registerName("deviceID");
        if ([device respondsToSelector:idSel]) {
            id devId = ((id (*)(id, SEL))objc_msgSend)(device, idSel);
            isOurs = enuma_str_matches_camera(devId);
        }
    }
    if (isOurs) {
        atomic_fetch_or(&gParsedDiag[3], (1u << 18));
        id ret = gOrigCopyStreamsWithPos ? gOrigCopyStreamsWithPos(self, _cmd, positions, deviceTypes, allowLoss, device, reqCtrl, errOut) : nil;
        if (![ret isKindOfClass:[NSArray class]] || [(NSArray *)ret count] == 0) {
            SEL streamsSel = sel_registerName("streams");
            if ([device respondsToSelector:streamsSel]) {
                id allStreams = ((id (*)(id, SEL))objc_msgSend)(device, streamsSel);
                if ([allStreams isKindOfClass:[NSArray class]] && [(NSArray *)allStreams count] > 0) {
                    atomic_fetch_or(&gParsedDiag[3], (1u << 19));
                    if (errOut) *errOut = 0;
                    c7_report_all();
                    return [allStreams copy];
                }
            }
        }
        if (errOut && *errOut != 0) {
            uint32_t cur = atomic_load(&gParsedDiag[3]);
            atomic_store(&gParsedDiag[3], (cur & 0xFFFF0000u) | ((uint32_t)(*errOut) & 0xFFFFu));
        }
        c7_report_all();
        return ret;
    }
    return gOrigCopyStreamsWithPos ? gOrigCopyStreamsWithPos(self, _cmd, positions, deviceTypes, allowLoss, device, reqCtrl, errOut) : nil;
}

static id hook_parsedCfgInit(id self, SEL _cmd, id sessionCfg, BOOL clientSetsTime, id restrictions)
{
    uint32_t prev = atomic_fetch_or(&gHookStage, 0x8000u);
    uint32_t p0 = atomic_load(&gParsedDiag[0]);
    uint32_t calls = ((p0 & 0xFFu) + 1u);
    if (calls > 255u) calls = 255u;
    p0 = (p0 & ~0xFFu) | calls;

    if (restrictions && [restrictions respondsToSelector:sel_registerName("allowAllConfigurations")]) {
        if (((BOOL (*)(id, SEL))objc_msgSend)(restrictions, sel_registerName("allowAllConfigurations"))) {
            p0 |= (1u << 11);
        }
    }

    uint32_t p1 = atomic_load(&gParsedDiag[1]);
    if (sessionCfg && [sessionCfg respondsToSelector:sel_registerName("connectionConfigurations")]) {
        NSArray *conns = ((id (*)(id, SEL))objc_msgSend)(sessionCfg, sel_registerName("connectionConfigurations"));
        if ([conns isKindOfClass:[NSArray class]] && conns.count > 0) {
            p0 |= (1u << 12);
            uint32_t ccnt = (conns.count > 255u) ? 255u : (uint32_t)conns.count;
            uint32_t firstPacked = ccnt;
            BOOL capturedFirst = NO;
            for (id conn in conns) {
                uint32_t mt = 0u;
                if ([conn respondsToSelector:sel_registerName("mediaType")]) {
                    mt = ((uint32_t (*)(id, SEL))objc_msgSend)(conn, sel_registerName("mediaType"));
                }
                const BOOL isVide = (mt == 0x76696465u); /* 'vide' */
                if (isVide) p0 |= (1u << 13);

                uint32_t srcType = 0u, srcDevType = 0u, srcPos = 0u, sinkType = 0u;
                BOOL hasFmt = NO;
                id srcCfg = [conn respondsToSelector:sel_registerName("sourceConfiguration")] ?
                            ((id (*)(id, SEL))objc_msgSend)(conn, sel_registerName("sourceConfiguration")) : nil;
                if (srcCfg) {
                    if ([srcCfg respondsToSelector:sel_registerName("sourceType")]) {
                        srcType = ((uint32_t (*)(id, SEL))objc_msgSend)(srcCfg, sel_registerName("sourceType"));
                    }
                    if ([srcCfg respondsToSelector:sel_registerName("sourceDeviceType")]) {
                        srcDevType = ((uint32_t (*)(id, SEL))objc_msgSend)(srcCfg, sel_registerName("sourceDeviceType"));
                    }
                    if ([srcCfg respondsToSelector:sel_registerName("sourcePosition")]) {
                        srcPos = ((uint32_t (*)(id, SEL))objc_msgSend)(srcCfg, sel_registerName("sourcePosition"));
                    }
                    if ([srcCfg respondsToSelector:sel_registerName("requiredFormat")]) {
                        hasFmt = (((id (*)(id, SEL))objc_msgSend)(srcCfg, sel_registerName("requiredFormat")) != nil);
                    }
                    if (srcType == 1u) p0 |= (1u << 14);
                    if (hasFmt) p0 |= (1u << 16);
                }
                id sinkCfg = [conn respondsToSelector:sel_registerName("sinkConfiguration")] ?
                             ((id (*)(id, SEL))objc_msgSend)(conn, sel_registerName("sinkConfiguration")) : nil;
                if (sinkCfg && [sinkCfg respondsToSelector:sel_registerName("sinkType")]) {
                    sinkType = ((uint32_t (*)(id, SEL))objc_msgSend)(sinkCfg, sel_registerName("sinkType"));
                    if (sinkType == 1u || sinkType == 10u) p0 |= (1u << 15);
                }
                if (!capturedFirst && (isVide || srcType == 1u)) {
                    firstPacked = ccnt | ((srcType & 0xFu) << 8) | ((srcDevType & 0x1Fu) << 12) |
                                  ((srcPos & 0x3u) << 17) | ((sinkType & 0x1Fu) << 19) |
                                  (isVide ? (1u << 24) : 0u) | (hasFmt ? (1u << 25) : 0u);
                    capturedFirst = YES;
                }
            }
            p1 = firstPacked;
        } else {
            uint32_t cfgId = 0u, srcCnt = 0u, presetCode = 0u;
            if ([sessionCfg respondsToSelector:sel_registerName("configurationID")]) {
                cfgId = (uint32_t)(((long long (*)(id, SEL))objc_msgSend)(sessionCfg, sel_registerName("configurationID")) & 0xFF);
            }
            if ([sessionCfg respondsToSelector:sel_registerName("sourceConfigurations")]) {
                NSArray *srcs = ((id (*)(id, SEL))objc_msgSend)(sessionCfg, sel_registerName("sourceConfigurations"));
                if ([srcs isKindOfClass:[NSArray class]]) {
                    srcCnt = (srcs.count > 255u) ? 255u : (uint32_t)srcs.count;
                }
            }
            if ([sessionCfg respondsToSelector:sel_registerName("sessionPreset")]) {
                id pre = ((id (*)(id, SEL))objc_msgSend)(sessionCfg, sel_registerName("sessionPreset"));
                if ([pre isKindOfClass:[NSString class]]) {
                    NSString *ps = (NSString *)pre;
                    if ([ps isEqualToString:@"AVCaptureSessionPresetHigh"]) presetCode = 1u;
                    else if ([ps isEqualToString:@"AVCaptureSessionPresetPhoto"]) presetCode = 2u;
                    else if ([ps isEqualToString:@"AVCaptureSessionPresetInputPriority"]) presetCode = 3u;
                    else if ([ps isEqualToString:@"AVCaptureSessionPreset1920x1080"]) presetCode = 4u;
                    else if ([ps isEqualToString:@"AVCaptureSessionPreset1280x720"]) presetCode = 5u;
                    else presetCode = 6u;
                }
            }
            p1 = (cfgId & 0xFFu) | ((srcCnt & 0xFFu) << 8) | ((presetCode & 0xFu) << 16) |
                 ((conns == nil) ? (1u << 20) : 0u);
        }
    }

    id ret = gOrigParsedCfgInit ? gOrigParsedCfgInit(self, _cmd, sessionCfg, clientSetsTime, restrictions) : nil;
    if (ret) {
        p0 |= (1u << 8);
        SEL emptySel = sel_registerName("empty");
        if ([ret respondsToSelector:emptySel] && ((BOOL (*)(id, SEL))objc_msgSend)(ret, emptySel)) {
            p0 |= (1u << 10);
        }
        SEL camSel = sel_registerName("parsedCameraSourceConfigurations");
        if ([ret respondsToSelector:camSel]) {
            NSArray *cams = ((id (*)(id, SEL))objc_msgSend)(ret, camSel);
            if ([cams isKindOfClass:[NSArray class]] && cams.count > 0) {
                p0 |= (1u << 17);
                prev |= atomic_fetch_or(&gHookStage, 0x10000u);
            }
        }
    } else {
        p0 |= (1u << 9);
    }

    atomic_store(&gParsedDiag[0], p0);
    atomic_store(&gParsedDiag[1], p1);
    c7_report_all();
    (void)prev;
    return ret;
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
    atomic_fetch_add(&gCallsInit, 1u);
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
    atomic_fetch_add(&gCallsAdd, 1u);
    BOOL changed = NO;
    NSArray *mapped = enuma_remap_source_infos(infos, "backingsAdd", &changed);
    if (gOrigBackingsAdd) {
        gOrigBackingsAdd(self, _cmd, mapped);
    }
    if (changed || (prev & 0x100u) == 0u) {
        c7_report_all();
    }
}

static void hook_backingsUpdate(id self, SEL _cmd, NSDictionary *entriesByID)
{
    atomic_fetch_or(&gHookStage, 0x100u);
    atomic_fetch_add(&gCallsAdd, 1u);
    if (![entriesByID isKindOfClass:[NSDictionary class]] || entriesByID.count == 0) {
        if (gOrigBackingsUpdate) gOrigBackingsUpdate(self, _cmd, entriesByID);
        return;
    }
    NSMutableDictionary *out = [NSMutableDictionary dictionaryWithCapacity:entriesByID.count];
    BOOL anyChanged = NO;
    for (id key in entriesByID) {
        id val = entriesByID[key];
        BOOL changed = NO;
        if ([val isKindOfClass:[NSDictionary class]]) {
            NSArray *mapped = enuma_remap_source_infos(@[val], "backingsUpdate", &changed);
            out[key] = (mapped && mapped.count > 0) ? mapped[0] : val;
        } else if ([val isKindOfClass:[NSArray class]]) {
            out[key] = enuma_remap_source_infos((NSArray *)val, "backingsUpdate", &changed);
        } else {
            out[key] = val;
        }
        if (changed) anyChanged = YES;
    }
    if (gOrigBackingsUpdate) {
        gOrigBackingsUpdate(self, _cmd, anyChanged ? out : entriesByID);
    }
    if (anyChanged) {
        c7_report_all();
    }
}

static NSArray *hook_backingsInfos(id self, SEL _cmd)
{
    const uint32_t prev = atomic_fetch_or(&gHookStage, 0x200u);
    atomic_fetch_add(&gCallsInfos, 1u);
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
                    const uint32_t prev = atomic_fetch_or(&gHookStage, 0x2000u);
                    if ((prev & 0x2000u) == 0u) {
                        c7_report_all();
                    }
                    return YES;
                }
            }
        }
    }
    return NO;
}

static NSArray *enuma_default_session_presets(void)
{
    static NSArray *sDefaultPresets = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        sDefaultPresets = @[
            @"AVCaptureSessionPresetPhoto",
            @"AVCaptureSessionPresetPhoto2592x1936",
            @"AVCaptureSessionPresetHigh",
            @"AVCaptureSessionPresetHigh60",
            @"AVCaptureSessionPresetMedium",
            @"AVCaptureSessionPresetLow",
            @"AVCaptureSessionPreset3840x2160",
            @"AVCaptureSessionPreset1920x1080",
            @"AVCaptureSessionPreset1280x720",
            @"AVCaptureSessionPresetiFrame1280x720",
            @"AVCaptureSessionPresetiFrame960x540",
            @"AVCaptureSessionPreset640x480",
            @"AVCaptureSessionPreset352x288",
            @"AVCaptureSessionPresetInputPriority",
        ];
    });
    return sDefaultPresets;
}

static Ivar enuma_find_format_dict_ivar(id fmt)
{
    if (!fmt) return NULL;
    Ivar iv = class_getInstanceVariable(object_getClass(fmt), "_formatDictionary");
    if (!iv) {
        Class bfmt = objc_getClass("FigCaptureSourceFormat");
        if (bfmt) iv = class_getInstanceVariable(bfmt, "_formatDictionary");
    }
    return iv;
}

static BOOL enuma_enrich_single_format(id fmt, BOOL setDefault)
{
    Ivar iv = enuma_find_format_dict_ivar(fmt);
    if (!iv) return NO;
    void **slot = (void **)((char *)(__bridge void *)fmt + ivar_getOffset(iv));
    void *oldPtr = *slot;
    id raw = (__bridge id)oldPtr;
    if (![raw isKindOfClass:[NSDictionary class]]) return NO;
    NSDictionary *orig = (NSDictionary *)raw;

    BOOL changed = NO;
    NSMutableDictionary *d = nil;
    NSArray *defaults = enuma_default_session_presets();

    id existingPresets = orig[@"AVCaptureSessionPresets"];
    if (![existingPresets isKindOfClass:[NSArray class]]) {
        if (!d) d = [orig mutableCopy];
        d[@"AVCaptureSessionPresets"] = defaults;
        changed = YES;
    } else {
        NSArray *ep = (NSArray *)existingPresets;
        NSMutableArray *merged = nil;
        for (NSString *p in defaults) {
            if (![ep containsObject:p]) {
                if (!merged) merged = [ep mutableCopy];
                [merged addObject:p];
            }
        }
        if (merged) {
            if (!d) d = [orig mutableCopy];
            d[@"AVCaptureSessionPresets"] = [merged copy];
            changed = YES;
        }
    }

    if (orig[@"CaptureStillsFromVideoStream"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"CaptureStillsFromVideoStream"] = @YES;
        changed = YES;
    }

    if (!setDefault) {
        id curDef = orig[@"DefaultActiveFormat"];
        if (curDef == nil || ([curDef isKindOfClass:[NSNumber class]] && [(NSNumber *)curDef boolValue])) {
            if (!d) d = [orig mutableCopy];
            d[@"DefaultActiveFormat"] = @NO;
            changed = YES;
        }
    } else if (orig[@"DefaultActiveFormat"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"DefaultActiveFormat"] = @YES;
        changed = YES;
    }

    id irisCur = orig[@"IrisSupported"];
    if (irisCur == nil || ([irisCur isKindOfClass:[NSNumber class]] && [(NSNumber *)irisCur boolValue])) {
        if (!d) d = [orig mutableCopy];
        d[@"IrisSupported"] = @NO;
        changed = YES;
    }

    id hpqCur = orig[@"HighPhotoQualitySupported"];
    if (hpqCur == nil || ([hpqCur isKindOfClass:[NSNumber class]] && [(NSNumber *)hpqCur boolValue])) {
        if (!d) d = [orig mutableCopy];
        d[@"HighPhotoQualitySupported"] = @NO;
        changed = YES;
    }

    id secCur = orig[@"SecondaryScalerUnavailable"];
    if (secCur == nil || ([secCur isKindOfClass:[NSNumber class]] && ![(NSNumber *)secCur boolValue])) {
        if (!d) d = [orig mutableCopy];
        d[@"SecondaryScalerUnavailable"] = @YES;
        changed = YES;
    }

    if (orig[@"AutoFocusSystem"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"AutoFocusSystem"] = @0;
        changed = YES;
    }

    if (orig[@"VideoFieldOfView"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"VideoFieldOfView"] = @65.0f;
        changed = YES;
    }

    if (orig[@"MinISO"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"MinISO"] = @50.0f;
        changed = YES;
    }
    if (orig[@"MaxISO"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"MaxISO"] = @1600.0f;
        changed = YES;
    }
    if (orig[@"MinExposureDuration"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"MinExposureDuration"] = @1000;
        changed = YES;
    }
    if (orig[@"MaxExposureDuration"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"MaxExposureDuration"] = @100000;
        changed = YES;
    }

    if (orig[@"VideoMinFrameRate"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"VideoMinFrameRate"] = @1;
        changed = YES;
    }
    if (orig[@"VideoMaxFrameRate"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"VideoMaxFrameRate"] = @30;
        changed = YES;
    }
    if (orig[@"VideoDefaultMinFrameRate"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"VideoDefaultMinFrameRate"] = @15;
        changed = YES;
    }
    if (orig[@"VideoDefaultMaxFrameRate"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"VideoDefaultMaxFrameRate"] = @30;
        changed = YES;
    }

    id origMinMap = orig[@"VideoDefaultMinFrameRatesForPresets"];
    if (![origMinMap isKindOfClass:[NSDictionary class]]) {
        if (!d) d = [orig mutableCopy];
        NSMutableDictionary *minMap = [NSMutableDictionary dictionaryWithCapacity:defaults.count];
        for (NSString *p in defaults) minMap[p] = @15;
        d[@"VideoDefaultMinFrameRatesForPresets"] = [minMap copy];
        changed = YES;
    } else {
        NSDictionary *om = (NSDictionary *)origMinMap;
        NSMutableDictionary *minMap = nil;
        for (NSString *p in defaults) {
            if (om[p] == nil) {
                if (!minMap) minMap = [om mutableCopy];
                minMap[p] = @15;
            }
        }
        if (minMap) {
            if (!d) d = [orig mutableCopy];
            d[@"VideoDefaultMinFrameRatesForPresets"] = [minMap copy];
            changed = YES;
        }
    }
    id origMaxMap = orig[@"VideoDefaultMaxFrameRatesForPresets"];
    if (![origMaxMap isKindOfClass:[NSDictionary class]]) {
        if (!d) d = [orig mutableCopy];
        NSMutableDictionary *maxMap = [NSMutableDictionary dictionaryWithCapacity:defaults.count];
        for (NSString *p in defaults) maxMap[p] = @30;
        d[@"VideoDefaultMaxFrameRatesForPresets"] = [maxMap copy];
        changed = YES;
    } else {
        NSDictionary *om = (NSDictionary *)origMaxMap;
        NSMutableDictionary *maxMap = nil;
        for (NSString *p in defaults) {
            if (om[p] == nil) {
                if (!maxMap) maxMap = [om mutableCopy];
                maxMap[p] = @30;
            }
        }
        if (maxMap) {
            if (!d) d = [orig mutableCopy];
            d[@"VideoDefaultMaxFrameRatesForPresets"] = [maxMap copy];
            changed = YES;
        }
    }

    id wObj = orig[@"Width"];
    id hObj = orig[@"Height"];
    NSNumber *w = [wObj isKindOfClass:[NSNumber class]] ? (NSNumber *)wObj : @1632;
    NSNumber *h = [hObj isKindOfClass:[NSNumber class]] ? (NSNumber *)hObj : @1224;

    if (orig[@"SensorWidth"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"SensorWidth"] = w;
        changed = YES;
    }
    if (orig[@"SensorHeight"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"SensorHeight"] = h;
        changed = YES;
    }

    if (orig[@"HighResStillImageDimensions"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"HighResStillImageDimensions"] = @[ @{ @"Width": w, @"Height": h } ];
        changed = YES;
    }

    if (orig[@"Name"] == nil) {
        if (!d) d = [orig mutableCopy];
        d[@"Name"] = [NSString stringWithFormat:@"enuma-%@x%@", w, h];
        changed = YES;
    }

    if (changed && d) {
        NSDictionary *newDict = [d copy];
        void *newPtr = (__bridge_retained void *)newDict;
        *slot = newPtr;
        if (oldPtr && oldPtr != newPtr) {
            CFRelease(oldPtr);
        }
    }
    return changed;
}

static BOOL enuma_enrich_format_dicts(NSArray *formats)
{
    if (![formats isKindOfClass:[NSArray class]] || formats.count == 0) return NO;
    SEL fmtSel = sel_registerName("format");
    BOOL anyChanged = NO;
    BOOL assignedDefault = NO;
    for (id fmt in formats) {
        uint32_t pix = [fmt respondsToSelector:fmtSel] ? ((uint32_t (*)(id, SEL))objc_msgSend)(fmt, fmtSel) : 0u;
        uint32_t ovr = 0u;
        Ivar ovrIv = class_getInstanceVariable(object_getClass(fmt), "_pixelFormatOverride");
        if (ovrIv) {
            ovr = *(uint32_t *)((char *)(__bridge void *)fmt + ivar_getOffset(ovrIv));
        }
        BOOL setDefault = NO;
        if (!assignedDefault && (pix == kEnumaPixFmt420f || pix == kEnumaPixFmt420v) && ovr == 0u) {
            setDefault = YES;
            assignedDefault = YES;
        }
        if (enuma_enrich_single_format(fmt, setDefault)) {
            anyChanged = YES;
        }
    }
    return anyChanged;
}

/* copyXPCEncoding returns a +1 xpc_object_t; keep void * so ARC never retains/releases it. */
static void *hook_copyXPCEncoding(id self, SEL _cmd)
{
    SEL fmtSel = sel_registerName("format");
    uint32_t pix = [self respondsToSelector:fmtSel] ? ((uint32_t (*)(id, SEL))objc_msgSend)(self, fmtSel) : 0u;
    uint32_t ovr = 0u;
    Ivar ovrIv = class_getInstanceVariable(object_getClass(self), "_pixelFormatOverride");
    if (ovrIv) {
        ovr = *(uint32_t *)((char *)(__bridge void *)self + ivar_getOffset(ovrIv));
    }
    BOOL keepDef = ((pix == kEnumaPixFmt420f || pix == kEnumaPixFmt420v) && ovr == 0u);
    if (keepDef) {
        Ivar fdIv = enuma_find_format_dict_ivar(self);
        if (fdIv) {
            id raw = (__bridge id)(*(void **)((char *)(__bridge void *)self + ivar_getOffset(fdIv)));
            if ([raw isKindOfClass:[NSDictionary class]]) {
                id curDef = ((NSDictionary *)raw)[@"DefaultActiveFormat"];
                if ([curDef isKindOfClass:[NSNumber class]] && ![(NSNumber *)curDef boolValue]) {
                    keepDef = NO;
                }
            }
        }
    }
    (void)enuma_enrich_single_format(self, keepDef);
    return gOrigCopyXPCEncoding ? gOrigCopyXPCEncoding(self, _cmd) : NULL;
}

static NSArray *hook_sessionPresets(id self, SEL _cmd)
{
    NSArray *orig = gOrigSessionPresets ? gOrigSessionPresets(self, _cmd) : nil;
    if ([orig isKindOfClass:[NSArray class]] && [orig containsObject:@"AVCaptureSessionPresetPhoto"]) {
        return orig;
    }
    NSArray *defaults = enuma_default_session_presets();
    if ([orig isKindOfClass:[NSArray class]] && orig.count > 0) {
        NSMutableArray *merged = [orig mutableCopy];
        for (NSString *p in defaults) {
            if (![merged containsObject:p]) [merged addObject:p];
        }
        return [merged copy];
    }
    return defaults;
}

static BOOL hook_capturesStills(id self, SEL _cmd)
{
    if (gOrigCapturesStills && gOrigCapturesStills(self, _cmd)) {
        return YES;
    }
    return YES;
}

static BOOL hook_isDefaultActive(id self, SEL _cmd)
{
    if (gOrigIsDefaultActive && gOrigIsDefaultActive(self, _cmd)) {
        return YES;
    }
    Ivar ovrIv = class_getInstanceVariable(object_getClass(self), "_pixelFormatOverride");
    if (ovrIv) {
        uint32_t ovr = *(uint32_t *)((char *)(__bridge void *)self + ivar_getOffset(ovrIv));
        if (ovr != 0u) return NO;
    }
    SEL fmtSel = sel_registerName("format");
    if ([self respondsToSelector:fmtSel]) {
        uint32_t pix = ((uint32_t (*)(id, SEL))objc_msgSend)(self, fmtSel);
        if (pix == kEnumaPixFmt420f || pix == kEnumaPixFmt420v) {
            return YES;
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
    atomic_fetch_add(&gCallsShared, 1u);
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
                Method mInitV = class_getInstanceMethod(cls, sel_registerName("initWithDefaultDeviceCreateFunction:cmioExtensionDeviceCreateFunction:cmioDiscoverySession:"));
                if (mInitV) {
                    gOrigVendorInit = (id (*)(id, SEL, void *, void *, id))method_setImplementation(mInitV, (IMP)hook_vendorInit);
                    atomic_store(&gVendorInitHooked, 1u);
                }
                Method mCopy = class_getInstanceMethod(cls, sel_registerName("copyDeviceWithID:forClient:informClientWhenDeviceAvailableAgain:error:"));
                if (mCopy) {
                    gOrigCopyDeviceWithID = (id (*)(id, SEL, id, int, BOOL, int *))method_setImplementation(mCopy, (IMP)hook_copyDeviceWithID);
                }
                Method mCopyStreams = class_getInstanceMethod(cls, sel_registerName("_copyStreamsWithPositions:deviceTypes:allowsStreamControlLoss:forDevice:requestControl:error:"));
                if (mCopyStreams) {
                    gOrigCopyStreamsWithPos = (id (*)(id, SEL, id, id, BOOL, id, BOOL, int *))method_setImplementation(mCopyStreams, (IMP)hook_copyStreamsWithPositions);
                }
                Method mCopyUIDs = class_getInstanceMethod(cls, sel_registerName("copyStreamsWithUniqueIDs:forDevice:error:"));
                if (mCopyUIDs) {
                    gOrigCopyStreamsWithUIDs = (id (*)(id, SEL, id, id, int *))method_setImplementation(mCopyUIDs, (IMP)hook_copyStreamsWithUIDs);
                }
                c7_logf("hooked BWFigCaptureDeviceVendor m=%d init=%d copy=%d streams=%d",
                        m != NULL ? 1 : 0, mInitV != NULL ? 1 : 0, mCopy != NULL ? 1 : 0, mCopyStreams != NULL ? 1 : 0);
                uint32_t kexp = 0u;
                if (mInitV && atomic_compare_exchange_strong(&gVendorKickDone, &kexp, 1u)) {
                    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
                        SEL sharedSel = sel_registerName("sharedCaptureDeviceVendor");
                        if ([cls respondsToSelector:sharedSel]) {
                            (void)((id (*)(id, SEL))objc_msgSend)(cls, sharedSel);
                        }
                        Class bCls = objc_getClass("FigCaptureSourceBackings");
                        if (bCls) {
                            check_existing_shared_backings(bCls);
                        }
                        c7_report_all();
                    });
                }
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
                Method mUpd = class_getInstanceMethod(cls, sel_registerName("updateSourceInfoDictionariesWithEntriesByDeviceIDs:"));
                if (mUpd) {
                    gOrigBackingsUpdate = (void (*)(id, SEL, NSDictionary *))method_setImplementation(mUpd, (IMP)hook_backingsUpdate);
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

    if (!atomic_load(&gParsedCfgHooked)) {
        Class cls = objc_getClass("FigCaptureSessionParsedConfiguration");
        if (cls) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gParsedCfgHooked, &exp, 1u)) {
                Method mCfg = class_getInstanceMethod(cls, sel_registerName("initWithSessionConfiguration:clientSetsUserInitiatedCaptureRequestTime:restrictions:"));
                if (mCfg) {
                    gOrigParsedCfgInit = (id (*)(id, SEL, id, BOOL, id))method_setImplementation(mCfg, (IMP)hook_parsedCfgInit);
                }
                c7_logf("hooked FigCaptureSessionParsedConfiguration init=%d", mCfg != NULL ? 1 : 0);
            }
        }
    }

    if (!atomic_load(&gFmtHooked)) {
        Class vfmt = objc_getClass("FigCaptureSourceVideoFormat");
        Class bfmt = objc_getClass("FigCaptureSourceFormat");
        if (vfmt && bfmt) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gFmtHooked, &exp, 1u)) {
                Method mPre = class_getInstanceMethod(vfmt, sel_registerName("AVCaptureSessionPresets"));
                if (mPre) {
                    gOrigSessionPresets = (NSArray *(*)(id, SEL))method_setImplementation(mPre, (IMP)hook_sessionPresets);
                }
                Method mStl = class_getInstanceMethod(vfmt, sel_registerName("capturesStillsFromVideoStream"));
                if (mStl) {
                    gOrigCapturesStills = (BOOL (*)(id, SEL))method_setImplementation(mStl, (IMP)hook_capturesStills);
                }
                Method mDef = class_getInstanceMethod(bfmt, sel_registerName("isDefaultActiveFormat"));
                if (mDef) {
                    gOrigIsDefaultActive = (BOOL (*)(id, SEL))method_setImplementation(mDef, (IMP)hook_isDefaultActive);
                }
                Method mXpc = class_getInstanceMethod(vfmt, sel_registerName("copyXPCEncoding"));
                if (mXpc) {
                    gOrigCopyXPCEncoding = (void *(*)(id, SEL))method_setImplementation(mXpc, (IMP)hook_copyXPCEncoding);
                }
                c7_logf("hooked FigCaptureSourceVideoFormat pre=%d stl=%d def=%d xpc=%d",
                        mPre != NULL ? 1 : 0, mStl != NULL ? 1 : 0, mDef != NULL ? 1 : 0, mXpc != NULL ? 1 : 0);
            }
        }
    }

    if (!atomic_load(&gGraphHooked)) {
        Class cls = objc_getClass("BWGraph");
        if (cls) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gGraphHooked, &exp, 1u)) {
                Method mCom = class_getInstanceMethod(cls, sel_registerName("commitConfigurationWithID:error:"));
                if (mCom) {
                    gOrigGraphCommit = (BOOL (*)(id, SEL, long long, NSError **))method_setImplementation(mCom, (IMP)hook_graphCommit);
                }
                Method mSt = class_getInstanceMethod(cls, sel_registerName("start:"));
                if (mSt) {
                    gOrigGraphStart = (BOOL (*)(id, SEL, NSError **))method_setImplementation(mSt, (IMP)hook_graphStart);
                }
            }
        }
    }

    if (!atomic_load(&gSrcNodeHooked)) {
        Class cls = objc_getClass("BWMultiStreamCameraSourceNode");
        if (cls) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gSrcNodeHooked, &exp, 1u)) {
                Method mSt = class_getInstanceMethod(cls, sel_registerName("start:"));
                if (mSt) {
                    gOrigSrcNodeStart = (BOOL (*)(id, SEL, NSError **))method_setImplementation(mSt, (IMP)hook_srcNodeStart);
                }
                Method mCfg = class_getInstanceMethod(cls, sel_registerName("configure:"));
                if (mCfg) {
                    gOrigSrcNodeConfigure = (int (*)(id, SEL, id))method_setImplementation(mCfg, (IMP)hook_srcNodeConfigure);
                }
            }
        }
    }

    if (!atomic_load(&gStreamHooked)) {
        Class cls = objc_getClass("BWFigVideoCaptureStream");
        if (cls) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong(&gStreamHooked, &exp, 1u)) {
                Method mFmt = class_getInstanceMethod(cls, sel_registerName("setActiveFormatIndex:"));
                if (mFmt) {
                    gOrigStreamSetFmt = (int (*)(id, SEL, int))method_setImplementation(mFmt, (IMP)hook_streamSetActiveFmt);
                }
            }
        }
    }
}

static BOOL all_hooks_installed(void)
{
    return atomic_load(&gVendorHooked) &&
           atomic_load(&gBackingsHooked) &&
           atomic_load(&gVideoDevHooked) &&
           atomic_load(&gParsedCfgHooked) &&
           atomic_load(&gFmtHooked) &&
           atomic_load(&gGraphHooked) &&
           atomic_load(&gSrcNodeHooked);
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
                    c7_report_all();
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
