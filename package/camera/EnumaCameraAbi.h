/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * EnumaCameraAbi.h — Shared kernel/userland ABI for Xiaomi Pad 5 Pro 5G (enuma)
 * Camera Phase 3 (C5 EnumaCamera IOService + IOUserClient <-> C6 enuma-camerad / C7 hook).
 *
 * Derived in architecture from rui12366B-UniXNU-gts7xlwifi/package/T970CameraAbi.h (BSD-2-Clause-Patent).
 *
 * Memory types mapped via IOConnectMapMemory64:
 *   0 (EnumaCameraMemoryControl): 4 KiB read/write EnumaCameraControl page
 *   1 (EnumaCameraMemoryFrames):  16 MiB pil_cdsp_region@0x87800000 (4 x 4 MiB, read-only WC)
 *
 * Lock-free tear-free consumer protocol (kernel never re-arms WM0 into `reading` slot):
 *   s = seq; idx = latest; reading = idx; memory_barrier; if (seq != s) retry;
 *   ... copy rows from frame base + buffer_offset[idx] with wide memcpy ...;
 *   reading = ENUMA_CAMERA_NONE;
 */
#ifndef ENUMA_CAMERA_ABI_H
#define ENUMA_CAMERA_ABI_H

#include <stdint.h>

#define ENUMA_CAMERA_MAGIC       0x454E434Du  /* 'ENCM' */
#define ENUMA_CAMERA_VERSION     1u
#define ENUMA_CAMERA_NONE        0xFFFFFFFFu
#define ENUMA_CAMERA_MAX_BUFFERS 4u

#define ENUMA_CAMERA_SLOT_FRONT       0u
#define ENUMA_CAMERA_SLOT_REAR        1u

#define ENUMA_CAMERA_FRONT_WIDTH      1640u
#define ENUMA_CAMERA_FRONT_HEIGHT     1232u
#define ENUMA_CAMERA_FRONT_STRIDE     2064u  /* align16(1640 * 10 / 8) = align16(2050) */

#define ENUMA_CAMERA_REAR_WIDTH       4096u
#define ENUMA_CAMERA_REAR_HEIGHT      3072u
#define ENUMA_CAMERA_REAR_STRIDE      5120u  /* align16(4096 * 10 / 8) */
#define ENUMA_CAMERA_REAR_BUFFERS     1u     /* 15 MiB frame inside 16 MiB pool */
#define ENUMA_CAMERA_DT_RAW10         0x2Bu
#define ENUMA_CAMERA_SLOT_BYTES       0x00400000u  /* 4 MiB per slot */
#define ENUMA_CAMERA_FRAME_POOL_BYTES (ENUMA_CAMERA_MAX_BUFFERS * ENUMA_CAMERA_SLOT_BYTES) /* 16 MiB */

enum {
    EnumaCameraStart       = 0,  /* no scalars: power front OV8856 and stream */
    EnumaCameraStop        = 1,  /* no scalars: stop stream and reverse power-down */
    EnumaCameraSetExposure = 2,  /* scalars: coarse_lines, gain_code (0,0 = auto) */
    EnumaCameraReport      = 3,  /* scalars: slot 0..11, value (C6 uses 0..3, C7 uses 4..7, parsed_diag uses 8..11) */
};

enum {
    EnumaCameraMemoryControl = 0,
    EnumaCameraMemoryFrames  = 1,
};

enum {
    EnumaCameraIdle      = 0,
    EnumaCameraStarting  = 1,
    EnumaCameraStreaming = 2,
    EnumaCameraStopped   = 3,
    EnumaCameraFailed    = 4,
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    volatile uint32_t state;
    volatile int32_t  error;
    volatile uint32_t width;
    volatile uint32_t height;
    volatile uint32_t stride;
    volatile uint32_t data_type;
    volatile uint32_t buffers;
    volatile uint32_t buffer_offset[ENUMA_CAMERA_MAX_BUFFERS];
    volatile uint32_t seq;
    volatile uint32_t latest;
    volatile uint32_t writing;
    volatile uint32_t reading;
    volatile uint64_t timestamp;
    volatile uint32_t exposure;
    volatile uint32_t gain;
    volatile uint32_t mean;
    volatile uint32_t timeouts;
    volatile uint32_t manual_exposure;
    volatile uint32_t manual_gain;
    volatile uint32_t frame_bytes;
    volatile uint32_t report[8];
    volatile uint32_t parsed_diag[4];
    volatile uint32_t active_camera;
    volatile uint32_t bayer_order;
} EnumaCameraControl;

#endif /* ENUMA_CAMERA_ABI_H */
