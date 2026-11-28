#include "IntelXeFramebufferMemory.hpp"
#include "IntelXeDisplayMode.hpp"

#ifdef KERNEL
#include <IOKit/IOLib.h>
#define XE_MEM_LOG(fmt, ...) IOLog("[IntelXe] FBMem: " fmt "\n", ##__VA_ARGS__)
#endif

namespace IntelXe {

IntelXeFramebufferMemory::~IntelXeFramebufferMemory() {
#ifdef KERNEL
    release();
#endif
}

bool IntelXeFramebufferMemory::computeLayout(uint32_t width, uint32_t height,
                                             uint32_t bytesPerPixel, uint32_t strideAlign,
                                             FramebufferLayout &outLayout) {
    outLayout = {};
    if (width == 0 || height == 0 || bytesPerPixel == 0 || strideAlign == 0) {
        return false;
    }
    if (width > 16384U || height > 16384U || bytesPerPixel > 16U) {
        return false;
    }

    uint32_t stride = 0;
    if (!DisplayModeTable::computeAlignedStride(width, bytesPerPixel, strideAlign, stride)) {
        return false;
    }

    const uint64_t rawSize = static_cast<uint64_t>(stride) * static_cast<uint64_t>(height);
    const uint64_t rem     = rawSize % kPageAlignBytes;
    const uint64_t aligned = (rem == 0) ? rawSize : (rawSize + (kPageAlignBytes - rem));

    if (aligned == 0 || aligned > kMaxFramebufferBytes) {
        return false;
    }

    outLayout.width         = width;
    outLayout.height        = height;
    outLayout.bytesPerPixel = bytesPerPixel;
    outLayout.bytesPerRow   = stride;
    outLayout.totalBytes    = aligned;
    outLayout.valid         = true;
    return true;
}

#ifdef KERNEL
bool IntelXeFramebufferMemory::allocateSoftwareBuffer(uint32_t width, uint32_t height,
                                                      uint32_t bytesPerPixel) {
    release();

    FramebufferLayout layout {};
    if (!computeLayout(width, height, bytesPerPixel, kGen12StrideAlign, layout)) {
        XE_MEM_LOG("Invalid framebuffer layout %ux%u bpp=%u", width, height, bytesPerPixel);
        return false;
    }

    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryKernelUserShared | kIOMapWriteCombineCache,
        static_cast<mach_vm_size_t>(layout.totalBytes),
        0);
    if (!desc) {
        XE_MEM_LOG("Failed to allocate contiguous software buffer (%llu bytes)",
                   static_cast<unsigned long long>(layout.totalBytes));
        return false;
    }

    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        XE_MEM_LOG("Failed to prepare IOBufferMemoryDescriptor");
        desc->release();
        return false;
    }

    IOByteCount segLen = 0;
    const IOPhysicalAddress phys = desc->getPhysicalSegment(0, &segLen);
    if (phys == 0 || segLen < layout.totalBytes) {
        XE_MEM_LOG("Contiguous physical segment unavailable (phys=0x%llx seg=%llu need=%llu)",
                   static_cast<unsigned long long>(phys),
                   static_cast<unsigned long long>(segLen),
                   static_cast<unsigned long long>(layout.totalBytes));
        desc->complete();
        desc->release();
        return false;
    }

    // Zero-initialize software framebuffer
    void *vaddr = desc->getBytesNoCopy();
    if (vaddr) {
        bzero(vaddr, static_cast<size_t>(layout.totalBytes));
    }

    fBuffer    = desc;
    fLayout    = layout;
    fPhysAddr  = static_cast<uint64_t>(phys);
    fBackend   = FramebufferBackendKind::SoftwareBuffer;
    fAllocated = true;

    XE_MEM_LOG("Allocated SoftwareBuffer %ux%u (stride=%u, size=%llu, phys=0x%llx)",
               fLayout.width, fLayout.height, fLayout.bytesPerRow,
               static_cast<unsigned long long>(fLayout.totalBytes),
               static_cast<unsigned long long>(fPhysAddr));
    return true;
}

void IntelXeFramebufferMemory::release() {
    if (fBuffer) {
        fBuffer->complete();
        fBuffer->release();
        fBuffer = nullptr;
    }
    fLayout    = {};
    fPhysAddr  = 0;
    fBackend   = FramebufferBackendKind::None;
    fAllocated = false;
}

IODeviceMemory *IntelXeFramebufferMemory::createApertureDeviceMemory() const {
    if (!fAllocated || fPhysAddr == 0 || fLayout.totalBytes == 0) {
        return nullptr;
    }
    return IODeviceMemory::withRange(
        static_cast<IOPhysicalAddress>(fPhysAddr),
        static_cast<IOPhysicalLength>(fLayout.totalBytes));
}
#endif

} // namespace IntelXe
