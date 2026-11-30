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

void IntelXeUserClient::releaseAllMappedSurfaces() {
    for (uint32_t i = 0; i < kMaxClientSurfaces; ++i) {
        // Keep the memory descriptor prepared if the GPU mapping cannot be
        // removed. Releasing it while stale PPGTT translations may still exist
        // would allow the task to reuse pages that the GPU could still access.
        if (fMappedSurfaces[i].kernelSlot != 0) {
            if (!fProvider ||
                !fProvider->unmapUserSurface(fMappedSurfaces[i].kernelSlot)) {
                XE_UC_LOG("WARNING: unable to unmap user surface slot %u; keeping its memory descriptor prepared",
                          fMappedSurfaces[i].kernelSlot);
                continue;
            }
            fMappedSurfaces[i].kernelSlot = 0;
        }
        if (fMappedSurfaces[i].desc) {
            fMappedSurfaces[i].desc->complete(kIODirectionInOut);
            fMappedSurfaces[i].desc->release();
            fMappedSurfaces[i].desc = nullptr;
        }
    }
}

void IntelXeUserClient::stop(IOService *provider) {
    releaseAllMappedSurfaces();
    fProvider = nullptr;
    IOUserClient::stop(provider);
}

IOReturn IntelXeUserClient::clientClose(void) {
    releaseAllMappedSurfaces();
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

        case kIntelXeSelectorMapUserSurface: {
            if (!fTask || !arguments->scalarInput || arguments->scalarInputCount < 2U ||
                !arguments->scalarOutput || arguments->scalarOutputCount < 2U) {
                return kIOReturnBadArgument;
            }
            const uint64_t userAddr = arguments->scalarInput[0];
            const uint64_t byteSize = arguments->scalarInput[1];
            const uint64_t maxBytes =
                static_cast<uint64_t>(IntelXe::IntelXeCommandSubmit::kMaxUserSurfacePages) * 4096ULL;
            if (userAddr < 0x1000ULL || byteSize == 0ULL || byteSize > maxBytes) {
                return kIOReturnBadArgument;
            }

            // Do all range arithmetic with explicit overflow checks before passing
            // the range to IOMemoryDescriptor. A wrapped end address could otherwise
            // describe a different task mapping than the caller requested.
            const uint64_t pageOffset = userAddr & 0xFFFULL;
            const uint64_t alignedAddr = userAddr & ~0xFFFULL;
            if (byteSize > (UINT64_MAX - pageOffset) ||
                (byteSize + pageOffset) > (UINT64_MAX - 0xFFFULL)) {
                return kIOReturnBadArgument;
            }
            const uint64_t coveredBytes = byteSize + pageOffset;
            const uint64_t alignedLen = (coveredBytes + 0xFFFULL) & ~0xFFFULL;
            if (alignedAddr > (UINT64_MAX - alignedLen) ||
                alignedLen == 0ULL || alignedLen > maxBytes) {
                return kIOReturnBadArgument;
            }
            const uint64_t pageCount64 = alignedLen >> 12;
            if (pageCount64 == 0ULL ||
                pageCount64 > IntelXe::IntelXeCommandSubmit::kMaxUserSurfacePages) {
                return kIOReturnBadArgument;
            }
            const uint32_t pageCount = static_cast<uint32_t>(pageCount64);

            uint32_t clientSlot = kMaxClientSurfaces;
            for (uint32_t i = 0; i < kMaxClientSurfaces; ++i) {
                if (!fMappedSurfaces[i].desc && fMappedSurfaces[i].kernelSlot == 0) {
                    clientSlot = i;
                    break;
                }
            }
            if (clientSlot >= kMaxClientSurfaces) {
                return kIOReturnNoResources;
            }

            IOMemoryDescriptor *desc = IOMemoryDescriptor::withAddressRange(
                static_cast<mach_vm_address_t>(alignedAddr),
                static_cast<mach_vm_size_t>(alignedLen),
                kIODirectionInOut,
                fTask);
            if (!desc) {
                return kIOReturnNoMemory;
            }
            if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
                desc->release();
                return kIOReturnVMError;
            }

            const size_t physBufBytes = static_cast<size_t>(pageCount) * sizeof(uint64_t);
            uint64_t *physPages = static_cast<uint64_t *>(IOMalloc(physBufBytes));
            if (!physPages) {
                desc->complete(kIODirectionInOut);
                desc->release();
                return kIOReturnNoMemory;
            }

            bool physOk = true;
            uint32_t pageIdx = 0;
            IOByteCount offset = 0;
            while (pageIdx < pageCount && offset < alignedLen) {
                IOByteCount segLen = 0;
                const IOPhysicalAddress segPhys =
                    desc->getPhysicalSegment(offset, &segLen, kIOMemoryMapperNone);
                if (segPhys == 0 || segLen < 4096U ||
                    (segPhys & 0xFFFULL) != 0ULL ||
                    (segLen & 0xFFFULL) != 0ULL ||
                    segLen > (alignedLen - offset)) {
                    physOk = false;
                    break;
                }
                const uint64_t segPages64 = segLen >> 12;
                if (segPages64 > static_cast<uint64_t>(pageCount - pageIdx)) {
                    physOk = false;
                    break;
                }
                const uint32_t segPages = static_cast<uint32_t>(segPages64);
                for (uint32_t s = 0; s < segPages; ++s) {
                    physPages[pageIdx++] = static_cast<uint64_t>(segPhys) +
                                            (static_cast<uint64_t>(s) << 12);
                }
                offset += segLen;
            }
            if (pageIdx != pageCount) {
                physOk = false;
            }

            uint32_t kernelSlot = 0;
            uint64_t gpuVaBase = 0;
            const bool mapped = physOk &&
                fProvider->mapUserSurfacePages(physPages, pageCount, kernelSlot, gpuVaBase);
            IOFree(physPages, physBufBytes);

            if (!mapped) {
                desc->complete(kIODirectionInOut);
                desc->release();
                return kIOReturnError;
            }

            fMappedSurfaces[clientSlot].kernelSlot = kernelSlot;
            fMappedSurfaces[clientSlot].desc       = desc;
            arguments->scalarOutput[0] = static_cast<uint64_t>(clientSlot + 1U);
            arguments->scalarOutput[1] = gpuVaBase + pageOffset;
            return kIOReturnSuccess;
        }

        case kIntelXeSelectorUnmapUserSurface: {
            if (!arguments->scalarInput || arguments->scalarInputCount < 1U) {
                return kIOReturnBadArgument;
            }
            const uint64_t handle = arguments->scalarInput[0];
            if (handle == 0ULL || handle > kMaxClientSurfaces) {
                return kIOReturnBadArgument;
            }
            const uint32_t idx = static_cast<uint32_t>(handle - 1U);
            if (!fMappedSurfaces[idx].desc && fMappedSurfaces[idx].kernelSlot == 0) {
                return kIOReturnNotFound;
            }
            if (fMappedSurfaces[idx].kernelSlot != 0) {
                if (!fProvider->unmapUserSurface(fMappedSurfaces[idx].kernelSlot)) {
                    // Preserve the prepared descriptor and handle so the caller
                    // can retry; never unpin pages while the GPU mapping may remain.
                    XE_UC_LOG("ERROR: failed to unmap user surface handle %llu; pages remain pinned",
                              static_cast<unsigned long long>(handle));
                    return kIOReturnError;
                }
                fMappedSurfaces[idx].kernelSlot = 0;
            }
            if (fMappedSurfaces[idx].desc) {
                fMappedSurfaces[idx].desc->complete(kIODirectionInOut);
                fMappedSurfaces[idx].desc->release();
                fMappedSurfaces[idx].desc = nullptr;
            }
            return kIOReturnSuccess;
        }

        default:
            return kIOReturnUnsupported;
    }
}
