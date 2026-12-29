// SPDX-License-Identifier: BSD-2-Clause-Patent
// EnumaCameraService.cpp — C5 IOService + IOUserClient for Xiaomi Pad 5 Pro 5G (enuma).
// Modeled on rui12366B-UniXNU-gts7xlwifi/package/T970CameraService.cpp (BSD-2-Clause-Patent).
// Compiled with __DATA,__mod_init_func removed by binding_board.py and late-registered by
// EnumaCameraDriver.cpp via OSMetaClass::preModLoad/postModLoad.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include "EnumaCameraAbi.h"

extern "C" IOMemoryDescriptor *enuma_camera_memory(uint32_t type);
extern "C" int enuma_camera_request(uint32_t selector, uint32_t a, uint32_t b);
// [0] = service state (1=published, <0 failed), [1] = opens | starts<<8 | maps<<16 | closes<<24
// [4..11] = report[0..7], [12..15] = parsed_diag[0..3]
extern "C" volatile uint32_t enuma_cam_c5_diag[16];

namespace {
void bump_ops(unsigned shift)
{
    uint32_t v = enuma_cam_c5_diag[1];
    uint32_t f = ((v >> shift) + 1u) & 0xFFu;
    enuma_cam_c5_diag[1] = (v & ~(0xFFu << shift)) | (f << shift);
}
}  // namespace

class EnumaCamera : public IOService {
    OSDeclareDefaultStructors(EnumaCamera)
public:
    bool startCamera(void)
    {
        setProperty("NativeSandboxGrantProcess", "*");
        setProperty("IOUserClientClass", "EnumaCameraUserClient");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(EnumaCamera, IOService)

class EnumaCameraUserClient : public IOUserClient {
    OSDeclareDefaultStructors(EnumaCameraUserClient)
    bool m_startedStream = false;
public:
    bool start(IOService *provider) override
    {
        if (!OSDynamicCast(EnumaCamera, provider) || !IOUserClient::start(provider)) {
            return false;
        }
        m_startedStream = false;
        bump_ops(0u);
        return true;
    }

    IOReturn clientClose(void) override
    {
        if (m_startedStream) {
            m_startedStream = false;
            (void)enuma_camera_request(EnumaCameraStop, 0u, 0u);
        }
        bump_ops(24u);
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override
    {
        IOMemoryDescriptor *m = enuma_camera_memory(type);
        if (!m) {
            return kIOReturnBadArgument;
        }
        *options = (type == EnumaCameraMemoryFrames) ? kIOMapReadOnly : 0u;
        *memory = m;
        bump_ops(16u);
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *args,
                            IOExternalMethodDispatch * /*dispatch*/,
                            OSObject * /*target*/,
                            void * /*reference*/) override
    {
        if (!args || args->structureInputSize != 0u) {
            return kIOReturnBadArgument;
        }
        uint32_t a = 0u, b = 0u;
        if (selector == EnumaCameraSetExposure || selector == EnumaCameraReport) {
            if (args->scalarInputCount != 2u) {
                return kIOReturnBadArgument;
            }
            a = static_cast<uint32_t>(args->scalarInput[0]);
            b = static_cast<uint32_t>(args->scalarInput[1]);
        } else if (selector > EnumaCameraReport || args->scalarInputCount != 0u) {
            return kIOReturnBadArgument;
        }
        if (selector == EnumaCameraStart) {
            bump_ops(8u);
        }
        const int rc = enuma_camera_request(selector, a, b);
        if (selector == EnumaCameraStart && rc == 0) {
            m_startedStream = true;
        } else if (selector == EnumaCameraStop) {
            m_startedStream = false;
        }
        if (rc == 0) return kIOReturnSuccess;
        if (rc == 1) return kIOReturnBusy;
        return kIOReturnNotReady;
    }
};
OSDefineMetaClassAndStructors(EnumaCameraUserClient, IOUserClient)

extern "C" void enuma_camera_service_start(void)
{
    EnumaCamera *camera = OSTypeAlloc(EnumaCamera);
    if (!camera || !camera->init() || !camera->attach(IOService::getPlatform())) {
        if (camera) camera->release();
        enuma_cam_c5_diag[0] = static_cast<uint32_t>(-1);
        return;
    }
    if (!camera->start(IOService::getPlatform()) || !camera->startCamera()) {
        enuma_cam_c5_diag[0] = static_cast<uint32_t>(-2);
        camera->detach(IOService::getPlatform());
        camera->release();
        return;
    }
    enuma_cam_c5_diag[0] = 1u;
    camera->release();
}
