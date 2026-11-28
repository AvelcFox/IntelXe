#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef KERNEL
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#endif

namespace IntelXe {

constexpr uint64_t kMaxFramebufferBytes = 256ULL * 1024ULL * 1024ULL; // Safety cap (256 MB)
constexpr uint64_t kPageAlignBytes      = 4096ULL;

enum class FramebufferBackendKind : uint8_t {
    None = 0,
    SoftwareBuffer,
    HardwareAperture // Reserved for future verified GGTT/BAR2 backend
};

struct FramebufferLayout {
    uint32_t width         = 0;
    uint32_t height        = 0;
    uint32_t bytesPerPixel = 0;
    uint32_t bytesPerRow   = 0;
    uint64_t totalBytes    = 0;
    bool     valid         = false;
};

class IntelXeFramebufferMemory {
public:
    IntelXeFramebufferMemory() = default;
    ~IntelXeFramebufferMemory();

    IntelXeFramebufferMemory(const IntelXeFramebufferMemory &) = delete;
    IntelXeFramebufferMemory &operator=(const IntelXeFramebufferMemory &) = delete;

    // Pure layout calculation (overflow-checked, host-testable)
    static bool computeLayout(uint32_t width, uint32_t height, uint32_t bytesPerPixel,
                              uint32_t strideAlign, FramebufferLayout &outLayout);

#ifdef KERNEL
    bool allocateSoftwareBuffer(uint32_t width, uint32_t height, uint32_t bytesPerPixel);
    void release();
    IODeviceMemory *createApertureDeviceMemory() const;
#endif

    bool isAllocated() const { return fAllocated; }
    FramebufferBackendKind backendKind() const { return fBackend; }
    const FramebufferLayout &layout() const { return fLayout; }
    uint64_t physicalAddress() const { return fPhysAddr; }

private:
    FramebufferLayout      fLayout {};
    FramebufferBackendKind fBackend   = FramebufferBackendKind::None;
    uint64_t               fPhysAddr  = 0;
    bool                   fAllocated = false;

#ifdef KERNEL
    IOBufferMemoryDescriptor *fBuffer = nullptr;
#endif
};

} // namespace IntelXe
