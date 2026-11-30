#include "IntelXeUserClient.hpp"
#include "IntelXePCI.hpp"
#include "IntelXeCommandSubmit.hpp"
#include "IntelXeRegisters.hpp"

#include <IOKit/IOLib.h>

#define XE_UC_LOG(fmt, ...) IOLog("[IntelXeUC] " fmt "\n", ##__VA_ARGS__)

OSDefineMetaClassAndStructors(IntelXeUserClient, IOUserClient)

bool IntelXeUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type,
                                     OSDictionary *properties) {
    if (!IOUserClient::initWithTask(owningTask, securityToken, type, properties)) {
        return false;
    }
    fTask = owningTask;
    return true;
}

bool IntelXeUserClient::start(IOService *provider) {
    if (!IOUserClient::start(provider)) {
        return false;
    }
    fProvider = OSDynamicCast(IntelXePCI, provider);
    if (!fProvider) {
        return false;
    }
    XE_UC_LOG("UserClient opened");
    return true;
}

void IntelXeUserClient::stop(IOService *provider) {
    fProvider = nullptr;
    IOUserClient::stop(provider);
}

IOReturn IntelXeUserClient::clientClose(void) {
    terminate();
    return kIOReturnSuccess;
}

IOReturn IntelXeUserClient::externalMethod(uint32_t selector,
                                           IOExternalMethodArguments *arguments,
                                           IOExternalMethodDispatch *,
                                           OSObject *,
                                           void *) {
    if (!fProvider || !arguments) {
        return kIOReturnBadArgument;
    }

    switch (selector) {
        case kIntelXeSelectorSubmitBlitBatch:
        case kIntelXeSelectorSubmitAndFlip: {
            if (!arguments->structureInput || arguments->structureInputSize == 0) {
                return kIOReturnBadArgument;
            }
            if ((arguments->structureInputSize % sizeof(IntelXe::XeBlitRect)) != 0) {
                return kIOReturnBadArgument;
            }
            const size_t rectCount =
                arguments->structureInputSize / sizeof(IntelXe::XeBlitRect);
            if (rectCount > IntelXe::IntelXeCommandSubmit::kMaxBatchRects) {
                return kIOReturnBadArgument;
            }
            const uint32_t count = static_cast<uint32_t>(rectCount);
            const auto *rects = static_cast<const IntelXe::XeBlitRect *>(arguments->structureInput);
            const bool doFlip = (selector == kIntelXeSelectorSubmitAndFlip);
            return fProvider->submitUserBlitBatch(rects, count, doFlip) ? kIOReturnSuccess : kIOReturnError;
        }

        case kIntelXeSelectorGetInfo: {
            if (!arguments->scalarOutput || arguments->scalarOutputCount < 5U) {
                return kIOReturnBadArgument;
            }
            const auto *surf = fProvider->gopScanoutSurface();
            arguments->scalarOutput[0] = surf ? surf->layout.width : 0ULL;
            arguments->scalarOutput[1] = surf ? surf->layout.height : 0ULL;
            arguments->scalarOutput[2] = surf ? surf->layout.strideBytes : 0ULL;
            arguments->scalarOutput[3] = fProvider->gopScanoutGgttOffset();
            arguments->scalarOutput[4] = fProvider->completedGpuSubmits();
            if (arguments->scalarOutputCount >= 6U) {
                arguments->scalarOutput[5] = fProvider->completedRcsSubmits();
            }
            return kIOReturnSuccess;
        }

        case kIntelXeSelectorSetDisplayMode: {
            if (!arguments->scalarInput || arguments->scalarInputCount < 1U) {
                return kIOReturnBadArgument;
            }
            const bool showGpuSurface = (arguments->scalarInput[0] != 0ULL);
            return fProvider->setScanoutVisible(showGpuSurface) ? kIOReturnSuccess : kIOReturnError;
        }

        case kIntelXeSelectorSubmitRcsBatch: {
            if (!arguments->structureInput || arguments->structureInputSize == 0 ||
                (arguments->structureInputSize % sizeof(uint32_t)) != 0 ||
                arguments->structureInputSize > 4096U) {
                return kIOReturnBadArgument;
            }
            const uint32_t dwordCount = static_cast<uint32_t>(arguments->structureInputSize / sizeof(uint32_t));
            const auto *dwords = static_cast<const uint32_t *>(arguments->structureInput);
            return fProvider->submitUserRcsBatch(dwords, dwordCount) ? kIOReturnSuccess : kIOReturnError;
        }

        case kIntelXeSelectorUploadRcsState: {
            if (!arguments->scalarInput || arguments->scalarInputCount < 1U ||
                !arguments->structureInput || arguments->structureInputSize == 0 ||
                arguments->structureInputSize > 4096U) {
                return kIOReturnBadArgument;
            }
            const uint64_t rawOffset = arguments->scalarInput[0];
            if (rawOffset > IntelXe::IntelXeCommandSubmit::kRcsStateHeapBytes) {
                return kIOReturnBadArgument;
            }
            return fProvider->uploadUserRcsState(static_cast<uint32_t>(rawOffset),
                                                 arguments->structureInput,
                                                 static_cast<uint32_t>(arguments->structureInputSize))
                ? kIOReturnSuccess : kIOReturnError;
        }

        case kIntelXeSelectorGetRcsHeapInfo: {
            if (!arguments->scalarOutput || arguments->scalarOutputCount < 4U) {
                return kIOReturnBadArgument;
            }
            arguments->scalarOutput[0] = fProvider->rcsStateHeapPpgttVa();
            arguments->scalarOutput[1] = fProvider->rcsStateHeapSize();
            arguments->scalarOutput[2] = fProvider->frontFbPpgttVa();
            arguments->scalarOutput[3] = fProvider->backFbPpgttVa();
            return kIOReturnSuccess;
        }

        default:
            return kIOReturnUnsupported;
    }
}
