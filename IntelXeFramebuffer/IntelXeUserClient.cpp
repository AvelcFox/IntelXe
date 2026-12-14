#include "IntelXeUserClient.hpp"
#include "IntelXePCI.hpp"
#include "IntelXeCommandSubmit.hpp"
#include "IntelXeRegisters.hpp"
#include "../Shared/IntelXeTypes.hpp"

#include <IOKit/IOLib.h>
#include <string.h>

#define XE_UC_LOG(fmt, ...) IOLog("[IntelXeUC] " fmt "\n", ##__VA_ARGS__)

namespace {

IOReturn copyUserTaskBuffer(task_t task, uint64_t userPtr, uint32_t byteSize,
                            uint32_t maxBytes, void **outBuf) {
    *outBuf = nullptr;
    if (byteSize == 0U) {
        return kIOReturnSuccess;
    }
    if (!task || userPtr < 0x1000ULL || byteSize > maxBytes ||
        userPtr > (UINT64_MAX - static_cast<uint64_t>(byteSize))) {
        return kIOReturnBadArgument;
    }

    IOMemoryDescriptor *desc = IOMemoryDescriptor::withAddressRange(
        static_cast<mach_vm_address_t>(userPtr),
        static_cast<mach_vm_size_t>(byteSize),
        kIODirectionOut,
        task);
    if (!desc) {
        return kIOReturnNoMemory;
    }
    if (desc->prepare(kIODirectionOut) != kIOReturnSuccess) {
        desc->release();
        return kIOReturnVMError;
    }

    void *buf = IOMalloc(byteSize);
    if (!buf) {
        desc->complete(kIODirectionOut);
        desc->release();
        return kIOReturnNoMemory;
    }

    const IOByteCount bytesRead = desc->readBytes(0, buf, byteSize);
    desc->complete(kIODirectionOut);
    desc->release();

    if (bytesRead != byteSize) {
        IOFree(buf, byteSize);
        return kIOReturnVMError;
    }

    *outBuf = buf;
    return kIOReturnSuccess;
}

} // namespace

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
        // When opened through IntelXeAccelerator, route GPU submissions to the active PCI provider.
        fProvider = IntelXePCI::sharedInstance();
    }
    if (!fProvider || fProvider->isInactive()) {
        fProvider = nullptr;
        return false;
    }

    const size_t tableBytes = sizeof(MappedClientSurface) * kMaxClientSurfaces;
    fMappedSurfaces = static_cast<MappedClientSurface *>(IOMalloc(tableBytes));
    if (!fMappedSurfaces) {
        fProvider = nullptr;
        return false;
    }
    bzero(fMappedSurfaces, tableBytes);

    XE_UC_LOG("UserClient opened");
    return true;
}

void IntelXeUserClient::releaseAllMappedSurfaces() {
    if (!fMappedSurfaces) {
        return;
    }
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
    bool anyPinned = false;
    if (fMappedSurfaces) {
        for (uint32_t i = 0; i < kMaxClientSurfaces; ++i) {
            if (fMappedSurfaces[i].desc || fMappedSurfaces[i].kernelSlot != 0) {
                anyPinned = true;
                break;
            }
        }
        if (!anyPinned) {
            IOFree(fMappedSurfaces, sizeof(MappedClientSurface) * kMaxClientSurfaces);
            fMappedSurfaces = nullptr;
        }
    }
    fProvider = nullptr;
    IOUserClient::stop(provider);
}

void IntelXeUserClient::free() {
    if (fMappedSurfaces) {
        IOFree(fMappedSurfaces, sizeof(MappedClientSurface) * kMaxClientSurfaces);
        fMappedSurfaces = nullptr;
    }
    IOUserClient::free();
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
            if (arguments->scalarOutputCount >= 5U) {
                arguments->scalarOutput[4] = fProvider->arenaBasePpgttVa();
            }
            return kIOReturnSuccess;
        }

        case kIntelXeSelectorMapUserSurface: {
            if (!fTask || !fMappedSurfaces ||
                !arguments->scalarInput || arguments->scalarInputCount < 2U ||
                !arguments->scalarOutput || arguments->scalarOutputCount < 2U) {
                return kIOReturnBadArgument;
            }
            uint64_t handle = 0ULL;
            uint64_t gpuVa = 0ULL;
            const IOReturn ret = mapUserSurfaceImpl(
                arguments->scalarInput[0],
                arguments->scalarInput[1],
                0ULL,
                handle,
                gpuVa);
            if (ret == kIOReturnSuccess) {
                arguments->scalarOutput[0] = handle;
                arguments->scalarOutput[1] = gpuVa;
            }
            return ret;
        }

        case kIntelXeSelectorMapUserSurfaceWithPolicy: {
            if (!fTask || !fMappedSurfaces ||
                !arguments->scalarInput || arguments->scalarInputCount < 3U ||
                !arguments->scalarOutput || arguments->scalarOutputCount < 2U) {
                return kIOReturnBadArgument;
            }
            uint64_t handle = 0ULL;
            uint64_t gpuVa = 0ULL;
            const IOReturn ret = mapUserSurfaceImpl(
                arguments->scalarInput[0],
                arguments->scalarInput[1],
                arguments->scalarInput[2],
                handle,
                gpuVa);
            if (ret == kIOReturnSuccess) {
                arguments->scalarOutput[0] = handle;
                arguments->scalarOutput[1] = gpuVa;
            }
            return ret;
        }

        case kIntelXeSelectorUnmapUserSurface: {
            if (!fMappedSurfaces || !arguments->scalarInput || arguments->scalarInputCount < 1U) {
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

        case kIntelXeSelectorSubmitRcsCommandTransaction: {
            if (!fTask || !arguments->structureInput ||
                arguments->structureInputSize != sizeof(IntelXe::XeRcsTransactionWire) ||
                !arguments->structureOutput ||
                arguments->structureOutputSize < sizeof(IntelXe::XeTransactionResultWire)) {
                return kIOReturnBadArgument;
            }
            const auto *wire = static_cast<const IntelXe::XeRcsTransactionWire *>(arguments->structureInput);
            if (wire->commandByteSize == 0U ||
                (wire->commandByteSize % sizeof(uint32_t)) != 0U ||
                wire->commandByteSize > IntelXe::IntelXeCommandSubmit::kMaxBatchBytes) {
                return kIOReturnBadArgument;
            }

            void *surfBuf = nullptr;
            void *dynBuf  = nullptr;
            void *isaBuf  = nullptr;
            void *genBuf  = nullptr;
            void *cmdBuf  = nullptr;

            IOReturn copyRet = copyUserTaskBuffer(
                fTask, wire->surfaceStateUserPtr, wire->surfaceStateSize,
                IntelXe::IntelXeCommandSubmit::kMaxSectionBytes, &surfBuf);
            if (copyRet == kIOReturnSuccess) {
                copyRet = copyUserTaskBuffer(
                    fTask, wire->dynamicStateUserPtr, wire->dynamicStateSize,
                    IntelXe::IntelXeCommandSubmit::kMaxSectionBytes, &dynBuf);
            }
            if (copyRet == kIOReturnSuccess) {
                copyRet = copyUserTaskBuffer(
                    fTask, wire->instructionUserPtr, wire->instructionSize,
                    IntelXe::IntelXeCommandSubmit::kMaxSectionBytes, &isaBuf);
            }
            if (copyRet == kIOReturnSuccess) {
                copyRet = copyUserTaskBuffer(
                    fTask, wire->generalStateUserPtr, wire->generalStateSize,
                    IntelXe::IntelXeCommandSubmit::kMaxSectionBytes, &genBuf);
            }
            if (copyRet == kIOReturnSuccess) {
                copyRet = copyUserTaskBuffer(
                    fTask, wire->commandsUserPtr, wire->commandByteSize,
                    IntelXe::IntelXeCommandSubmit::kMaxBatchBytes, &cmdBuf);
            }

            bool ok = false;
            IntelXe::RcsSubmitResult res {};
            if (copyRet == kIOReturnSuccess) {
                IntelXe::RcsTransactionInput tx {};
                tx.surfaceState    = surfBuf;
                tx.surfaceSize     = wire->surfaceStateSize;
                tx.dynamicState    = dynBuf;
                tx.dynamicSize     = wire->dynamicStateSize;
                tx.instructionData = isaBuf;
                tx.instructionSize = wire->instructionSize;
                tx.generalState    = genBuf;
                tx.generalSize     = wire->generalStateSize;
                tx.commands        = static_cast<const uint32_t *>(cmdBuf);
                tx.commandDwords   = wire->commandByteSize / sizeof(uint32_t);
                tx.patchSba        = (wire->patchStateBaseAddresses != 0U);
                ok = fProvider->submitUserRcsTransaction(tx, res);
            }

            if (surfBuf) IOFree(surfBuf, wire->surfaceStateSize);
            if (dynBuf)  IOFree(dynBuf, wire->dynamicStateSize);
            if (isaBuf)  IOFree(isaBuf, wire->instructionSize);
            if (genBuf)  IOFree(genBuf, wire->generalStateSize);
            if (cmdBuf)  IOFree(cmdBuf, wire->commandByteSize);

            if (copyRet != kIOReturnSuccess) {
                return copyRet;
            }

            auto *outWire = static_cast<IntelXe::XeTransactionResultWire *>(arguments->structureOutput);
            bzero(outWire, sizeof(IntelXe::XeTransactionResultWire));
            outWire->gpuStartNs = res.gpuStartNs;
            outWire->gpuEndNs   = res.gpuEndNs;
            outWire->submitSeq  = fProvider->completedRcsSubmits();
            outWire->status     = ok ? 0U : 1U;
            return ok ? kIOReturnSuccess : kIOReturnError;
        }

        case kIntelXeSelectorSubmitBcsCommandBatch: {
            if (!arguments->structureInput || arguments->structureInputSize == 0U ||
                (arguments->structureInputSize % sizeof(uint32_t)) != 0U ||
                arguments->structureInputSize > 65536U) {
                return kIOReturnBadArgument;
            }
            const uint32_t dwordCount = static_cast<uint32_t>(arguments->structureInputSize / sizeof(uint32_t));
            const auto *dwords = static_cast<const uint32_t *>(arguments->structureInput);
            return fProvider->submitUserBcsCommandBatch(dwords, dwordCount)
                ? kIOReturnSuccess : kIOReturnError;
        }

        default:
            return kIOReturnUnsupported;
    }
}

IOReturn IntelXeUserClient::mapUserSurfaceImpl(uint64_t userAddr, uint64_t byteSize,
                                               uint64_t requestedPolicy,
                                               uint64_t &outHandle, uint64_t &outGpuVa) {
    outHandle = 0ULL;
    outGpuVa = 0ULL;
    if (!fTask || !fProvider || !fMappedSurfaces) {
        return kIOReturnBadArgument;
    }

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

    // Keep live PPGTT policy Uncached (PAT=0) until CPU/GPU PPAT programming is verified.
    (void)requestedPolicy;
    const IntelXe::PpgttCachePolicy effectivePolicy = IntelXe::PpgttCachePolicy::Uncached;

    uint32_t kernelSlot = 0;
    uint64_t gpuVaBase = 0;
    const bool mapped = physOk &&
        fProvider->mapUserSurfacePages(physPages, pageCount, kernelSlot, gpuVaBase, effectivePolicy);
    IOFree(physPages, physBufBytes);

    if (!mapped) {
        desc->complete(kIODirectionInOut);
        desc->release();
        return kIOReturnError;
    }

    fMappedSurfaces[clientSlot].kernelSlot = kernelSlot;
    fMappedSurfaces[clientSlot].desc       = desc;
    outHandle = static_cast<uint64_t>(clientSlot + 1U);
    outGpuVa  = gpuVaBase + pageOffset;
    return kIOReturnSuccess;
}
