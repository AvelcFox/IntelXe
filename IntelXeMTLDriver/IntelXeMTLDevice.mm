#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <objc/runtime.h>
#import <os/log.h>
#import <dispatch/dispatch.h>
#include <cstdlib>
#include <cstring>

#include "IntelXeGen12Pipeline.hpp"
#include "IntelXeGen12Isa.hpp"
#include "IntelXeMslFrontend.hpp"
#include "IntelXeShaderCompiler.hpp"
#include "Shared/IntelXeConstants.hpp"
#include "Shared/IntelXeTypes.hpp"
#include "Shared/IntelXeTextureSampling.hpp"

// Direct bridge to live IntelXeUserClient on IntelXePCI or IntelXeAccelerator (BCS0/RCS0/GPGPU)
namespace {
struct XeBlitRectWire {
    uint16_t x1;
    uint16_t y1;
    uint16_t x2;
    uint16_t y2;
    uint32_t color;
};
struct XePendingTransaction {
    std::vector<uint8_t> surfaceState;
    std::vector<uint8_t> dynamicState;
    std::vector<uint8_t> instructionData;
    std::vector<uint8_t> generalState;
    std::vector<uint32_t> commands;
    bool patchSba = true;
    bool isGpgpu = false;
};
constexpr uint32_t kXeSelectorSubmitBlitBatch             = 0;
constexpr uint32_t kXeSelectorGetInfo                     = 1;
constexpr uint32_t kXeSelectorSubmitRcsBatch              = 4;
constexpr uint32_t kXeSelectorUploadRcsState              = 5;
constexpr uint32_t kXeSelectorGetRcsHeapInfo              = 6;
constexpr uint32_t kXeSelectorMapUserSurface              = 7;
constexpr uint32_t kXeSelectorUnmapUserSurface            = 8;
constexpr uint32_t kXeSelectorSubmitRcsCommandTransaction = 9;
constexpr uint32_t kXeSelectorSubmitBcsCommandBatch       = 10;
constexpr uint32_t kXeSelectorMapUserSurfaceWithPolicy    = 11;
} // namespace

@protocol IntelXePpgttDeviceBridge <NSObject>
- (BOOL)mapUserBuffer:(const void *)ptr size:(size_t)size outHandle:(uint64_t *)outHandle outGpuVa:(uint64_t *)outGpuVa;
- (void)unmapUserBufferHandle:(uint64_t)handle;
@end

// ============================================================================
// Private Metal.framework IOAccelerator base class declarations
// Resolved dynamically from /System/Library/Frameworks/Metal.framework/Metal
// ============================================================================

@interface MTLIOAccelDevice : NSObject
- (instancetype)initWithAcceleratorPort:(io_service_t)acceleratorPort;
- (io_service_t)acceleratorPort;
- (uint64_t)registryID;
- (void *)deviceRef;
- (void *)sharedRef;
- (uint64_t)sharedMemorySize;
- (uint64_t)dedicatedMemorySize;
- (uint64_t)recommendedMaxWorkingSetSize;
@end

@interface MTLIOAccelCommandQueue : NSObject
- (instancetype)initWithDevice:(MTLIOAccelDevice *)device descriptor:(MTLCommandQueueDescriptor *)descriptor;
@end

@interface MTLIOAccelCommandBuffer : NSObject
- (instancetype)initWithQueue:(MTLIOAccelCommandQueue *)queue retainedReferences:(BOOL)retainedReferences;
- (void)commit;
- (void)waitUntilCompleted;
@end

@interface MTLIOAccelRenderCommandEncoder : NSObject
- (instancetype)initWithCommandBuffer:(MTLIOAccelCommandBuffer *)commandBuffer descriptor:(MTLRenderPassDescriptor *)descriptor;
- (void)endEncoding;
@end

@interface MTLIOAccelBlitCommandEncoder : NSObject
- (instancetype)initWithCommandBuffer:(MTLIOAccelCommandBuffer *)commandBuffer;
- (void)endEncoding;
@end

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wprotocol"
#pragma clang diagnostic ignored "-Wobjc-protocol-property-synthesis"
#pragma clang diagnostic ignored "-Wproperty-attribute-mismatch"

// ============================================================================
// IntelXeMTLBuffer
// ============================================================================

@interface IntelXeMTLBuffer : NSObject <MTLBuffer> {
    void *_storage;
    NSUInteger _length;
    NSUInteger _allocatedLength;
    MTLResourceOptions _options;
    BOOL _ownsStorage;
    uint64_t _ppgttHandle;
    uint64_t _ppgttGpuVa;
    void (^_deallocator)(void *, NSUInteger);
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithDevice:(id<MTLDevice>)device length:(NSUInteger)length options:(MTLResourceOptions)options;
- (instancetype)initWithDevice:(id<MTLDevice>)device bytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options;
- (instancetype)initWithDevice:(id<MTLDevice>)device bytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *, NSUInteger))deallocator;
- (uint64_t)gpuAddress;
@end

@implementation IntelXeMTLBuffer

- (instancetype)initWithDevice:(id<MTLDevice>)device length:(NSUInteger)length options:(MTLResourceOptions)options {
    self = [super init];
    if (self) {
        _device = device;
        _length = length;
        _options = options;
        _ownsStorage = YES;
        const NSUInteger sm = (options >> 4U) & 0xFU;
        if (sm == MTLStorageModeMemoryless ||
            length == 0U || length > (256U * 1024U * 1024U) ||
            length > (NSUIntegerMax - 4095U)) {
            return nil;
        }
        size_t allocSize = (length > 0) ? ((length + 4095U) & ~((NSUInteger)4095U)) : 4096U;
        if (posix_memalign(&_storage, 4096U, allocSize) != 0) {
            _storage = nullptr;
            return nil;
        }
        _allocatedLength = allocSize;
        memset(_storage, 0, allocSize);
    }
    return self;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device bytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options {
    self = [self initWithDevice:device length:length options:options];
    if (self && bytes && length > 0) {
        memcpy(_storage, bytes, length);
    }
    return self;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device bytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *, NSUInteger))deallocator {
    self = [super init];
    if (self) {
        _device = device;
        const NSUInteger sm = (options >> 4U) & 0xFU;
        if (sm == MTLStorageModeMemoryless ||
            !pointer || length == 0U || length > (256U * 1024U * 1024U) ||
            length > (NSUIntegerMax - 4095U)) {
            return nil;
        }
        _storage = pointer;
        _length = length;
        _options = options;
        _ownsStorage = NO;
        _allocatedLength = (length + 4095U) & ~((NSUInteger)4095U);
        _deallocator = [deallocator copy];
    }
    return self;
}

- (void)dealloc {
    // Unmap before releasing the CPU allocation: the kernel pins these pages
    // while the PPGTT mapping exists.
    if (_ppgttHandle != 0ULL &&
        [_device conformsToProtocol:@protocol(IntelXePpgttDeviceBridge)]) {
        [(id<IntelXePpgttDeviceBridge>)_device unmapUserBufferHandle:_ppgttHandle];
        _ppgttHandle = 0ULL;
        _ppgttGpuVa = 0ULL;
    }
    if (_deallocator && _storage) {
        _deallocator(_storage, _length);
    } else if (_ownsStorage && _storage) {
        free(_storage);
    }
    _storage = nullptr;
}

- (void *)contents { return _storage; }
- (NSUInteger)length { return _length; }
- (uint64_t)gpuAddress {
    if (_ppgttGpuVa != 0ULL) {
        return _ppgttGpuVa;
    }
    if (!_storage || _length == 0U || _length > (16U * 1024U * 1024U) ||
        ![_device conformsToProtocol:@protocol(IntelXePpgttDeviceBridge)]) {
        return 0ULL;
    }

    @synchronized (self) {
        if (_ppgttGpuVa == 0ULL) {
            id<IntelXePpgttDeviceBridge> bridge = (id<IntelXePpgttDeviceBridge>)_device;
            uint64_t handle = 0ULL;
            uint64_t gpuVa = 0ULL;
            if ([bridge mapUserBuffer:_storage size:_length
                            outHandle:&handle outGpuVa:&gpuVa] &&
                handle != 0ULL && gpuVa != 0ULL) {
                _ppgttHandle = handle;
                _ppgttGpuVa = gpuVa;
            }
        }
    }
    return _ppgttGpuVa;
}
- (MTLStorageMode)storageMode { return (MTLStorageMode)((_options >> 4) & 0xF); }
- (MTLCPUCacheMode)cpuCacheMode { return (MTLCPUCacheMode)(_options & 0xF); }
- (MTLResourceOptions)resourceOptions { return _options; }
- (NSUInteger)allocatedSize { return _allocatedLength; }
- (void)didModifyRange:(NSRange)range { (void)range; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { return state; }
- (int)responsibleProcess { return 0; }
- (void)setResponsibleProcess:(int)pid { (void)pid; }
- (kern_return_t)setOwnerWithIdentity:(task_id_token_t)identity { (void)identity; return KERN_SUCCESS; }
- (BOOL)isComplete { return YES; }
- (void)waitUntilComplete {}
- (BOOL)isPurgeable { return NO; }
- (BOOL)doesAliasResource:(id<MTLResource>)resource { return resource == self; }
- (BOOL)doesAliasAllResources:(const id<MTLResource> *)resources count:(NSUInteger)count {
    (void)resources; (void)count; return NO;
}
- (BOOL)doesAliasAnyResources:(const id<MTLResource> *)resources count:(NSUInteger)count {
    for (NSUInteger i = 0; i < count; ++i) {
        if (resources && resources[i] == self) return YES;
    }
    return NO;
}
- (NSUInteger)protectionOptions { return 0U; }
- (MTLResourceOptions)unfilteredResourceOptions { return _options; }
- (uint64_t)resourceIndex { return 0ULL; }
- (id)annotation { return nil; }
- (void)setAnnotation:(id)annotation { (void)annotation; }
- (NSData *)annotationData { return nil; }
- (void)setAnnotationData:(NSData *)data { (void)data; }
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLBuffer: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeTracked; }
- (id<MTLHeap>)heap { return nil; }
- (NSUInteger)heapOffset { return 0U; }
- (BOOL)isAliasable { return NO; }
- (void)makeAliasable {}
- (void)addDebugMarker:(NSString *)marker range:(NSRange)range { (void)marker; (void)range; }
- (void)removeAllDebugMarkers {}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                    offset:(NSUInteger)offset
                               bytesPerRow:(NSUInteger)bytesPerRow {
    (void)descriptor; (void)offset; (void)bytesPerRow;
    return nil;
}
- (id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                          offset:(NSUInteger)offset
                                     bytesPerRow:(NSUInteger)bytesPerRow
                                   bytesPerImage:(NSUInteger)bytesPerImage {
    (void)bytesPerImage;
    return [self newTextureWithDescriptor:descriptor offset:offset bytesPerRow:bytesPerRow];
}
- (id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                          offset:(NSUInteger)offset
                                     bytesPerRow:(NSUInteger)bytesPerRow {
    return [self newTextureWithDescriptor:descriptor offset:offset bytesPerRow:bytesPerRow];
}
- (id<MTLTexture>)newTiledTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                         offset:(NSUInteger)offset
                                    bytesPerRow:(NSUInteger)bytesPerRow {
    return [self newTextureWithDescriptor:descriptor offset:offset bytesPerRow:bytesPerRow];
}
- (id<MTLTexture>)newTiledTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                         offset:(NSUInteger)offset
                                    bytesPerRow:(NSUInteger)bytesPerRow
                                  bytesPerImage:(NSUInteger)bytesPerImage {
    (void)bytesPerImage;
    return [self newTextureWithDescriptor:descriptor offset:offset bytesPerRow:bytesPerRow];
}
- (IOSurfaceRef)iosurface { return nullptr; }
- (id<MTLBuffer>)newRemoteBufferViewForDevice:(id<MTLDevice>)device {
    (void)device;
    return nil;
}

@end

// ============================================================================
// IntelXeMTLTexture (supports both heap-backed and IOSurface-backed textures)
// ============================================================================

@interface IntelXeMTLTexture : NSObject <MTLTexture> {
    IOSurfaceRef _iosurface;
    NSUInteger _iosurfacePlane;
    void *_heapPixels;
    size_t _heapAllocBytes;
    NSUInteger _bytesPerRow;
    NSUInteger _bytesPerPixel;
    MTLTextureDescriptor *_desc;
    uint64_t _ppgttHandle;
    uint64_t _ppgttGpuVa;
    NSUInteger _readLockCount;
    NSUInteger _writeLockCount;
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLTextureDescriptor *)desc iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane;
- (void)clearWithColor:(MTLClearColor)color;
- (uint8_t *)lockPixelBase:(BOOL)readOnly bytesPerRow:(NSUInteger *)outBpr bytesPerPixel:(NSUInteger *)outBpp;
- (void)unlockPixelBase:(BOOL)readOnly;
- (uint64_t)mapIntoPpgttIfNeeded;
- (uint64_t)gpuVirtualAddress;
- (NSUInteger)rowPitchBytes;
- (BOOL)isBGRA8RenderTarget;
- (BOOL)aliasesTexture:(IntelXeMTLTexture *)other;
- (BOOL)sharesIOSurface:(IntelXeMTLTexture *)other;
@end

static NSUInteger bytesPerPixelForFormat(MTLPixelFormat fmt) {
    switch (fmt) {
        case MTLPixelFormatA8Unorm:
        case MTLPixelFormatR8Unorm:
        case MTLPixelFormatR8Snorm:
        case MTLPixelFormatR8Uint:
        case MTLPixelFormatR8Sint:
            return 1;
        case MTLPixelFormatR16Unorm:
        case MTLPixelFormatR16Float:
        case MTLPixelFormatRG8Unorm:
        case MTLPixelFormatDepth16Unorm:
            return 2;
        case MTLPixelFormatRGBA16Float:
        case MTLPixelFormatRGBA16Unorm:
        case MTLPixelFormatRG32Float:
            return 8;
        case MTLPixelFormatRGBA32Float:
            return 16;
        case MTLPixelFormatBGRA8Unorm:
        case MTLPixelFormatBGRA8Unorm_sRGB:
        case MTLPixelFormatRGBA8Unorm:
        case MTLPixelFormatRGBA8Unorm_sRGB:
        case MTLPixelFormatR32Float:
        case MTLPixelFormatR32Uint:
        case MTLPixelFormatR32Sint:
        case MTLPixelFormatRG16Float:
        case MTLPixelFormatRG16Unorm:
        case MTLPixelFormatRG16Uint:
        case MTLPixelFormatRG16Sint:
        case MTLPixelFormatRGB10A2Unorm:
        case MTLPixelFormatRG11B10Float:
            return 4;
        default:
            return 0; // Compressed and unhandled formats must not be treated as linear 4-byte pixels.
    }
}

@implementation IntelXeMTLTexture

- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLTextureDescriptor *)desc iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane {
    self = [super init];
    if (self) {
        if (!desc || desc.storageMode == MTLStorageModeMemoryless ||
            desc.textureType != MTLTextureType2D || desc.mipmapLevelCount != 1U ||
            desc.arrayLength != 1U || desc.sampleCount != 1U || desc.depth != 1U ||
            desc.width == 0U || desc.height == 0U) {
            return nil;
        }
        const NSUInteger pixelBytes = bytesPerPixelForFormat(desc.pixelFormat);
        if (pixelBytes == 0U || desc.width > (SIZE_MAX / pixelBytes)) return nil;
        _device = device;
        _desc = [desc copy];
        _iosurfacePlane = plane;
        _bytesPerPixel = pixelBytes;
        if (surface) {
            const size_t planeCount = IOSurfaceGetPlaneCount(surface);
            if ((planeCount > 0U && plane >= planeCount) ||
                (planeCount == 0U && plane != 0U)) return nil;
            CFRetain(surface);
            _iosurface = surface;
            _bytesPerRow = planeCount > 0U
                ? IOSurfaceGetBytesPerRowOfPlane(surface, plane)
                : IOSurfaceGetBytesPerRow(surface);
            const size_t planeWidth = planeCount > 0U
                ? IOSurfaceGetWidthOfPlane(surface, plane) : IOSurfaceGetWidth(surface);
            const size_t planeHeight = planeCount > 0U
                ? IOSurfaceGetHeightOfPlane(surface, plane) : IOSurfaceGetHeight(surface);
            if (_bytesPerRow < desc.width * _bytesPerPixel ||
                planeWidth < desc.width || planeHeight < desc.height ||
                desc.height > (SIZE_MAX / _bytesPerRow)) return nil;
        } else {
            if (_bytesPerPixel == 0U || desc.width == 0U || desc.height == 0U ||
                desc.width > ((SIZE_MAX - 63U) / _bytesPerPixel)) {
                return nil;
            }
            _bytesPerRow = ((desc.width * _bytesPerPixel) + 63U) & ~63U;
            const size_t depth = desc.depth > 0U ? desc.depth : 1U;
            if (_bytesPerRow == 0U || desc.height > (SIZE_MAX / _bytesPerRow)) {
                return nil;
            }
            const size_t sliceBytes = _bytesPerRow * desc.height;
            if (depth > (SIZE_MAX / sliceBytes)) {
                return nil;
            }
            const size_t total = sliceBytes * depth;
            if (total == 0U || total > (256U * 1024U * 1024U) ||
                total > (SIZE_MAX - 4095U)) {
                return nil;
            }
            _heapAllocBytes = (total + 4095U) & ~static_cast<size_t>(4095U);
            if (posix_memalign(&_heapPixels, 4096U, _heapAllocBytes) != 0) {
                _heapPixels = nullptr;
                _heapAllocBytes = 0U;
                return nil;
            }
            memset(_heapPixels, 0, total);
        }
    }
    return self;
}

- (uint64_t)mapIntoPpgttIfNeeded {
    if (_ppgttGpuVa != 0ULL) {
        return _ppgttGpuVa;
    }
    if (![_device conformsToProtocol:@protocol(IntelXePpgttDeviceBridge)]) {
        return 0ULL;
    }
    id<IntelXePpgttDeviceBridge> bridge = (id<IntelXePpgttDeviceBridge>)_device;
    const void *basePtr = nullptr;
    size_t byteSize = 0;
    BOOL lockedIoSurface = NO;
    if (_iosurface) {
        if (IOSurfaceLock(_iosurface, kIOSurfaceLockReadOnly, nullptr) == KERN_SUCCESS) {
            lockedIoSurface = YES;
        } else {
            return 0ULL;
        }
        if (IOSurfaceGetPlaneCount(_iosurface) > 0U) {
            basePtr = IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane);
            if (basePtr) {
                // A plane base may point into the middle of the IOSurface allocation.
                // Map only that plane's actual byte range, not the whole allocation
                // starting at an interior pointer.
                const size_t planePitch = IOSurfaceGetBytesPerRowOfPlane(_iosurface, _iosurfacePlane);
                const size_t planeHeight = IOSurfaceGetHeightOfPlane(_iosurface, _iosurfacePlane);
                if (planePitch != 0U && planeHeight != 0U &&
                    planeHeight <= (SIZE_MAX / planePitch)) {
                    byteSize = planePitch * planeHeight;
                }
            }
        } else if (_iosurfacePlane == 0U) {
            basePtr = IOSurfaceGetBaseAddress(_iosurface);
            byteSize = IOSurfaceGetAllocSize(_iosurface);
        }
    } else if (_heapPixels && _heapAllocBytes > 0) {
        basePtr = _heapPixels;
        byteSize = _heapAllocBytes;
    }
    if (basePtr && byteSize > 0 && byteSize <= (16U * 1024U * 1024U)) {
        uint64_t handle = 0, gpuVa = 0;
        if ([bridge mapUserBuffer:basePtr size:byteSize outHandle:&handle outGpuVa:&gpuVa]) {
            _ppgttHandle = handle;
            _ppgttGpuVa  = gpuVa;
        }
    }
    if (lockedIoSurface) {
        IOSurfaceUnlock(_iosurface, kIOSurfaceLockReadOnly, nullptr);
    }
    return _ppgttGpuVa;
}

- (uint64_t)gpuVirtualAddress {
    return [self mapIntoPpgttIfNeeded];
}

- (NSUInteger)rowPitchBytes {
    return _bytesPerRow;
}

- (BOOL)isBGRA8RenderTarget {
    return _desc.pixelFormat == MTLPixelFormatBGRA8Unorm;
}

- (BOOL)sharesIOSurface:(IntelXeMTLTexture *)other {
    return other && _iosurface && other->_iosurface && _iosurface == other->_iosurface;
}

- (BOOL)aliasesTexture:(IntelXeMTLTexture *)other {
    if (!other) return NO;
    if (_iosurface || other->_iosurface) {
        return [self sharesIOSurface:other] && _iosurfacePlane == other->_iosurfacePlane;
    }
    return _heapPixels && _heapPixels == other->_heapPixels;
}

- (void)dealloc {
    if (_ppgttHandle != 0ULL && [_device conformsToProtocol:@protocol(IntelXePpgttDeviceBridge)]) {
        [(id<IntelXePpgttDeviceBridge>)_device unmapUserBufferHandle:_ppgttHandle];
        _ppgttHandle = 0ULL;
        _ppgttGpuVa  = 0ULL;
    }
    if (_iosurface) {
        CFRelease(_iosurface);
        _iosurface = nullptr;
    }
    if (_heapPixels) {
        free(_heapPixels);
        _heapPixels = nullptr;
    }
}

- (uint8_t *)lockPixelBase:(BOOL)readOnly bytesPerRow:(NSUInteger *)outBpr bytesPerPixel:(NSUInteger *)outBpp {
    if (outBpr) *outBpr = _bytesPerRow;
    if (outBpp) *outBpp = _bytesPerPixel;
    if (_iosurface) {
        const uint32_t options = readOnly ? kIOSurfaceLockReadOnly : 0U;
        if (IOSurfaceLock(_iosurface, options, nullptr) != KERN_SUCCESS) return nullptr;
        uint8_t *base = IOSurfaceGetPlaneCount(_iosurface) > 0U
            ? (uint8_t *)IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane)
            : (_iosurfacePlane == 0U ? (uint8_t *)IOSurfaceGetBaseAddress(_iosurface) : nullptr);
        if (!base) {
            IOSurfaceUnlock(_iosurface, options, nullptr);
            return nullptr;
        }
        if (readOnly) ++_readLockCount;
        else ++_writeLockCount;
        return base;
    }
    return (uint8_t *)_heapPixels;
}

- (void)unlockPixelBase:(BOOL)readOnly {
    if (!_iosurface) return;
    if (readOnly) {
        if (_readLockCount == 0U) return;
        --_readLockCount;
        IOSurfaceUnlock(_iosurface, kIOSurfaceLockReadOnly, nullptr);
    } else {
        if (_writeLockCount == 0U) return;
        --_writeLockCount;
        IOSurfaceUnlock(_iosurface, 0U, nullptr);
    }
}

- (void)clearWithColor:(MTLClearColor)color {
    if (_bytesPerPixel != 4) return;
    uint8_t r = (uint8_t)(fmin(fmax(color.red, 0.0), 1.0) * 255.0);
    uint8_t g = (uint8_t)(fmin(fmax(color.green, 0.0), 1.0) * 255.0);
    uint8_t b = (uint8_t)(fmin(fmax(color.blue, 0.0), 1.0) * 255.0);
    uint8_t a = (uint8_t)(fmin(fmax(color.alpha, 0.0), 1.0) * 255.0);
    uint32_t bgra = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;

    uint8_t *base = nullptr;
    if (_iosurface) {
        if (IOSurfaceLock(_iosurface, 0U, nullptr) != KERN_SUCCESS) return;
        base = IOSurfaceGetPlaneCount(_iosurface) > 0U
            ? (uint8_t *)IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane)
            : (_iosurfacePlane == 0U ? (uint8_t *)IOSurfaceGetBaseAddress(_iosurface) : nullptr);
    } else {
        base = (uint8_t *)_heapPixels;
    }
    if (base) {
        NSUInteger w = _desc.width;
        NSUInteger h = _desc.height;
        for (NSUInteger y = 0; y < h; ++y) {
            uint32_t *row = (uint32_t *)(base + y * _bytesPerRow);
            for (NSUInteger x = 0; x < w; ++x) {
                row[x] = bgra;
            }
        }
    }
    if (_iosurface) {
        IOSurfaceUnlock(_iosurface, 0, nullptr);
    }
}

- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level withBytes:(const void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow {
    if (level != 0U || !pixelBytes || region.origin.z != 0U || region.size.depth != 1U ||
        region.origin.x > _desc.width || region.origin.y > _desc.height ||
        region.size.width > (_desc.width - region.origin.x) ||
        region.size.height > (_desc.height - region.origin.y) ||
        region.size.width > (SIZE_MAX / _bytesPerPixel)) return;
    const NSUInteger rowBytes = region.size.width * _bytesPerPixel;
    if (bytesPerRow < rowBytes ||
        (region.size.height > 0U && bytesPerRow > (SIZE_MAX / region.size.height))) return;
    uint8_t *base = nullptr;
    if (_iosurface) {
        if (IOSurfaceLock(_iosurface, 0U, nullptr) != KERN_SUCCESS) return;
        base = IOSurfaceGetPlaneCount(_iosurface) > 0U
            ? (uint8_t *)IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane)
            : (_iosurfacePlane == 0U ? (uint8_t *)IOSurfaceGetBaseAddress(_iosurface) : nullptr);
    } else {
        base = (uint8_t *)_heapPixels;
    }
    if (base) {
        for (NSUInteger y = 0; y < region.size.height; ++y) {
            uint8_t *dst = base + (region.origin.y + y) * _bytesPerRow + region.origin.x * _bytesPerPixel;
            const uint8_t *src = (const uint8_t *)pixelBytes + y * bytesPerRow;
            memcpy(dst, src, rowBytes);
        }
    }
    if (_iosurface) {
        IOSurfaceUnlock(_iosurface, 0, nullptr);
    }
}

- (void)replaceRegion:(MTLRegion)region
                mipmapLevel:(NSUInteger)level
                      slice:(NSUInteger)slice
                  withBytes:(const void *)pixelBytes
                bytesPerRow:(NSUInteger)bytesPerRow
              bytesPerImage:(NSUInteger)bytesPerImage {
    if (slice != 0U || (region.size.height > 0U &&
        bytesPerRow > (SIZE_MAX / region.size.height)) ||
        bytesPerImage < bytesPerRow * region.size.height) return;
    [self replaceRegion:region mipmapLevel:level withBytes:pixelBytes bytesPerRow:bytesPerRow];
}

- (void)getBytes:(void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow fromRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level {
    if (level != 0U || !pixelBytes || region.origin.z != 0U || region.size.depth != 1U ||
        region.origin.x > _desc.width || region.origin.y > _desc.height ||
        region.size.width > (_desc.width - region.origin.x) ||
        region.size.height > (_desc.height - region.origin.y) ||
        region.size.width > (SIZE_MAX / _bytesPerPixel)) return;
    const NSUInteger rowBytes = region.size.width * _bytesPerPixel;
    if (bytesPerRow < rowBytes ||
        (region.size.height > 0U && bytesPerRow > (SIZE_MAX / region.size.height))) return;
    uint8_t *base = nullptr;
    if (_iosurface) {
        if (IOSurfaceLock(_iosurface, kIOSurfaceLockReadOnly, nullptr) != KERN_SUCCESS) return;
        base = IOSurfaceGetPlaneCount(_iosurface) > 0U
            ? (uint8_t *)IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane)
            : (_iosurfacePlane == 0U ? (uint8_t *)IOSurfaceGetBaseAddress(_iosurface) : nullptr);
    } else {
        base = (uint8_t *)_heapPixels;
    }
    if (base) {
        for (NSUInteger y = 0; y < region.size.height; ++y) {
            const uint8_t *src = base + (region.origin.y + y) * _bytesPerRow + region.origin.x * _bytesPerPixel;
            uint8_t *dst = (uint8_t *)pixelBytes + y * bytesPerRow;
            memcpy(dst, src, rowBytes);
        }
    }
    if (_iosurface) {
        IOSurfaceUnlock(_iosurface, kIOSurfaceLockReadOnly, nullptr);
    }
}

- (void)getBytes:(void *)pixelBytes
              bytesPerRow:(NSUInteger)bytesPerRow
            bytesPerImage:(NSUInteger)bytesPerImage
               fromRegion:(MTLRegion)region
              mipmapLevel:(NSUInteger)level
                    slice:(NSUInteger)slice {
    if (slice != 0U || (region.size.height > 0U &&
        bytesPerRow > (SIZE_MAX / region.size.height)) ||
        bytesPerImage < bytesPerRow * region.size.height) return;
    [self getBytes:pixelBytes bytesPerRow:bytesPerRow fromRegion:region mipmapLevel:level];
}

- (id<MTLTexture>)parentTexture { return nil; }
- (NSUInteger)parentRelativeLevel { return 0U; }
- (NSUInteger)parentRelativeSlice { return 0U; }
- (id<MTLBuffer>)buffer { return nil; }
- (NSUInteger)bufferOffset { return 0U; }
- (NSUInteger)bufferBytesPerRow { return 0U; }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeTracked; }
- (id<MTLHeap>)heap { return nil; }
- (NSUInteger)heapOffset { return 0U; }
- (BOOL)isAliasable { return NO; }
- (void)makeAliasable {}
- (void)addDebugMarker:(NSString *)marker range:(NSRange)range { (void)marker; (void)range; }
- (void)removeAllDebugMarkers {}
- (MTLTextureType)textureType { return _desc.textureType; }
- (MTLPixelFormat)pixelFormat { return _desc.pixelFormat; }
- (NSUInteger)width { return _desc.width; }
- (NSUInteger)height { return _desc.height; }
- (NSUInteger)depth { return _desc.depth; }
- (NSUInteger)mipmapLevelCount { return _desc.mipmapLevelCount; }
- (NSUInteger)sampleCount { return _desc.sampleCount; }
- (NSUInteger)arrayLength { return _desc.arrayLength; }
- (MTLTextureUsage)usage { return _desc.usage; }
- (MTLStorageMode)storageMode { return _desc.storageMode; }
- (MTLCPUCacheMode)cpuCacheMode { return _desc.cpuCacheMode; }
- (MTLResourceOptions)resourceOptions { return _desc.resourceOptions; }
- (MTLResourceOptions)unfilteredResourceOptions { return _desc.resourceOptions; }
- (NSUInteger)protectionOptions { return 0U; }
- (uint64_t)resourceIndex { return 0ULL; }
- (uint64_t)gpuAddress { return [self gpuVirtualAddress]; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid = { (uint64_t)(uintptr_t)self }; return rid; }
- (MTLTextureSwizzleChannels)swizzle { return _desc.swizzle; }
- (BOOL)allowGPUOptimizedContents { return _desc.allowGPUOptimizedContents; }
- (BOOL)isCompressed { return NO; }
- (MTLTextureCompressionType)compressionType { return MTLTextureCompressionTypeLossless; }
- (NSUInteger)compressionFootprint { return 0U; }
- (NSUInteger)firstMipmapInTail { return 0U; }
- (NSUInteger)tailSizeInBytes { return 0U; }
- (BOOL)isSparse { return NO; }
- (BOOL)isDrawable { return NO; }
- (NSUInteger)numFaces { return 1U; }
- (NSUInteger)rotation { return 0U; }
- (id<MTLResource>)rootResource { return nil; }
- (MTLSharedTextureHandle *)newSharedTextureHandle { return nil; }
- (id<MTLTexture>)remoteStorageTexture { return nil; }
- (id<MTLTexture>)newRemoteTextureViewForDevice:(id<MTLDevice>)device { (void)device; return nil; }
- (IOSurfaceRef)iosurface { return _iosurface; }
- (NSUInteger)iosurfacePlane { return _iosurfacePlane; }
- (BOOL)isFramebufferOnly { return NO; }
- (BOOL)isShareable { return _iosurface != nullptr; }
- (NSUInteger)allocatedSize {
    if (_iosurface) {
        if (IOSurfaceGetPlaneCount(_iosurface) > 0U) {
            const size_t pitch = IOSurfaceGetBytesPerRowOfPlane(_iosurface, _iosurfacePlane);
            const size_t height = IOSurfaceGetHeightOfPlane(_iosurface, _iosurfacePlane);
            return (pitch != 0U && height <= (SIZE_MAX / pitch)) ? pitch * height : 0U;
        }
        return IOSurfaceGetAllocSize(_iosurface);
    }
    return _heapAllocBytes;
}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { return state; }
- (int)responsibleProcess { return 0; }
- (void)setResponsibleProcess:(int)pid { (void)pid; }
- (kern_return_t)setOwnerWithIdentity:(task_id_token_t)identity { (void)identity; return KERN_SUCCESS; }
- (BOOL)isComplete { return YES; }
- (void)waitUntilComplete {}
- (BOOL)isPurgeable { return NO; }
- (BOOL)doesAliasResource:(id<MTLResource>)resource { return resource == self; }
- (BOOL)doesAliasAllResources:(const id<MTLResource> *)resources count:(NSUInteger)count {
    (void)resources; (void)count; return NO;
}
- (BOOL)doesAliasAnyResources:(const id<MTLResource> *)resources count:(NSUInteger)count {
    for (NSUInteger i = 0; i < count; ++i) {
        if (resources && resources[i] == self) return YES;
    }
    return NO;
}
- (id)annotation { return nil; }
- (void)setAnnotation:(id)annotation { (void)annotation; }
- (NSData *)annotationData { return nil; }
- (void)setAnnotationData:(NSData *)data { (void)data; }
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLTexture: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}

- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat {
    return pixelFormat == _desc.pixelFormat ? self : nil;
}

- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat
                                    textureType:(MTLTextureType)textureType
                                         levels:(NSRange)levelRange
                                         slices:(NSRange)sliceRange {
    if (pixelFormat != _desc.pixelFormat || textureType != MTLTextureType2D ||
        levelRange.location != 0U || levelRange.length != 1U ||
        sliceRange.location != 0U || sliceRange.length != 1U) {
        return nil;
    }
    return self;
}

- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat
                                    textureType:(MTLTextureType)textureType
                                         levels:(NSRange)levelRange
                                         slices:(NSRange)sliceRange
                                        swizzle:(MTLTextureSwizzleChannels)swizzle {
    (void)swizzle;
    return [self newTextureViewWithPixelFormat:pixelFormat
                                   textureType:textureType
                                        levels:levelRange
                                        slices:sliceRange];
}

@end

// ============================================================================
// ============================================================================
// Sync Primitives: MTLEvent / MTLSharedEvent / MTLFence
// ============================================================================

@interface IntelXeMTLEvent : NSObject <MTLEvent>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) uint64_t signaledValue;
@end

@implementation IntelXeMTLEvent
@end

@interface IntelXeMTLSharedEventHandle : MTLSharedEventHandle
@property (nonatomic, strong) IntelXeMTLEvent *backingEvent;
@end

@implementation IntelXeMTLSharedEventHandle
@end

@interface IntelXeMTLSharedEvent : NSObject <MTLSharedEvent> {
    uint64_t _signaledValue;
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@end

@implementation IntelXeMTLSharedEvent
- (uint64_t)signaledValue {
    return __atomic_load_n(&_signaledValue, __ATOMIC_ACQUIRE);
}
- (void)setSignaledValue:(uint64_t)signaledValue {
    __atomic_store_n(&_signaledValue, signaledValue, __ATOMIC_RELEASE);
}
- (void)notifyListener:(MTLSharedEventListener *)listener atValue:(uint64_t)value block:(MTLSharedEventNotificationBlock)block {
    if (!block) return;
    dispatch_queue_t q = listener.dispatchQueue ?: dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    dispatch_async(q, ^{
        block(self, value);
    });
}
- (MTLSharedEventHandle *)newSharedEventHandle {
    return (MTLSharedEventHandle *)[IntelXeMTLSharedEventHandle new];
}
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)milliseconds {
    (void)milliseconds;
    return [self signaledValue] >= value;
}
@end

@interface IntelXeMTLFence : NSObject <MTLFence>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@end

@implementation IntelXeMTLFence
@end

// ============================================================================
// Pipeline / Sampler / DepthStencil States
// ============================================================================

@interface IntelXeMTLRenderPipelineState : NSObject <MTLRenderPipelineState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) IntelXe::Gen12::CompiledGen12Shader vertexShader;
@property (nonatomic, assign) IntelXe::Gen12::CompiledGen12Shader fragmentShader;
@property (nonatomic, assign) BOOL alphaBlendEnabled;
@property (nonatomic, assign) BOOL customIsaCompiled;
@property (nonatomic, assign) BOOL psUsesSampler;
@end

@implementation IntelXeMTLRenderPipelineState
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 1024; }
- (BOOL)threadgroupSizeMatchesTileSize { return NO; }
- (NSUInteger)imageblockSampleLength { return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid = { (uint64_t)(uintptr_t)self }; return rid; }
- (NSUInteger)imageblockMemoryLengthForDimensions:(MTLSize)imageblockDimensions { (void)imageblockDimensions; return 0U; }
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLRenderPipelineState: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}
@end

@interface IntelXeMTLSamplerState : NSObject <MTLSamplerState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) MTLSamplerMinMagFilter minFilter;
@property (nonatomic, assign) MTLSamplerMinMagFilter magFilter;
@property (nonatomic, assign) MTLSamplerAddressMode sAddressMode;
@property (nonatomic, assign) MTLSamplerAddressMode tAddressMode;
@property (nonatomic, assign) BOOL supported;
@end
@implementation IntelXeMTLSamplerState
- (MTLResourceID)gpuResourceID { MTLResourceID rid = { (uint64_t)(uintptr_t)self }; return rid; }
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLSamplerState: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}
@end

@interface IntelXeMTLDepthStencilState : NSObject <MTLDepthStencilState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) MTLCompareFunction depthCompareFunction;
@property (nonatomic, assign) BOOL depthWriteEnabled;
@end
@implementation IntelXeMTLDepthStencilState
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLDepthStencilState: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}
@end

// ============================================================================
// IntelXeMTLFunction / IntelXeMTLLibrary / IntelXeMTLComputePipelineState
// ============================================================================

@interface IntelXeMTLFunction : NSObject <MTLFunction>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) MTLFunctionType functionType;
@property (nonatomic, assign) BOOL builtinShader;
@property (nonatomic, copy) NSString *mslSource;
@property (nonatomic, strong) NSData *rawAirData;
@end

@implementation IntelXeMTLFunction
- (NSArray<MTLVertexAttribute *> *)vertexAttributes { return @[]; }
- (NSArray<MTLAttribute *> *)stageInputAttributes { return @[]; }
- (NSDictionary<NSString *, MTLFunctionConstant *> *)functionConstantsDictionary { return @{}; }
- (MTLFunctionOptions)options { return MTLFunctionOptionNone; }
- (MTLPatchType)patchType { return MTLPatchTypeNone; }
- (NSInteger)patchControlPointCount { return -1; }
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)bufferIndex {
    (void)bufferIndex; return nil;
}
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)bufferIndex
                                                 reflection:(MTLAutoreleasedArgument *)reflection {
    (void)bufferIndex; if (reflection) *reflection = nil; return nil;
}
- (NSData *)bitCodeHash {
    uint8_t digest[32] {};
    const char *s = _name.UTF8String ?: "intelxe";
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; s[i] != '\0'; ++i) {
        h ^= static_cast<uint8_t>(s[i]);
        h *= 1099511628211ULL;
    }
    memcpy(digest, &h, sizeof(h));
    return [NSData dataWithBytes:digest length:sizeof(digest)];
}
- (NSData *)bitcodeData { return _rawAirData; }
- (NSString *)unpackedFilePath { return nil; }
- (NSInteger)lineNumber { return 0; }
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLFunction: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}
@end

@interface IntelXeMTLLibrary : NSObject <MTLLibrary>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, copy) NSArray<NSString *> *parsedFunctionNames;
@property (nonatomic, assign) BOOL supportsBuiltinShaders;
@property (nonatomic, copy) NSString *mslSource;
@property (nonatomic, strong) NSData *rawAirData;
@property (nonatomic, copy) NSDictionary<NSString *, NSNumber *> *functionStageMap;
@end

@implementation IntelXeMTLLibrary
- (NSArray<NSString *> *)functionNames {
    return _parsedFunctionNames ?: @[];
}
- (NSArray<NSString *> *)externFunctionNames { return @[]; }
- (NSString *)installName { return nil; }
- (NSString *)overrideTriple { return nil; }
- (void)setOverrideTriple:(NSString *)triple { (void)triple; }
- (BOOL)shaderValidationEnabled { return NO; }
- (void)setShaderValidationEnabled:(BOOL)enabled { (void)enabled; }
- (MTLLibraryType)type { return MTLLibraryTypeExecutable; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)functionName {
    if (!functionName || functionName.length == 0U) return nil;
    IntelXeMTLFunction *fn = [IntelXeMTLFunction new];
    fn.device = _device;
    fn.name = functionName;
    fn.builtinShader = self.supportsBuiltinShaders;
    fn.mslSource = self.mslSource;
    fn.rawAirData = self.rawAirData;
    NSNumber *mappedStage = self.functionStageMap[functionName];
    if (mappedStage != nil) {
        fn.functionType = (MTLFunctionType)mappedStage.unsignedIntegerValue;
    } else if ([fn.name containsString:@"vert"] || [fn.name containsString:@"vs"] || [fn.name hasPrefix:@"v_"]) {
        fn.functionType = MTLFunctionTypeVertex;
    } else if ([fn.name containsString:@"frag"] || [fn.name containsString:@"fs"] || [fn.name containsString:@"ps"] || [fn.name hasPrefix:@"f_"]) {
        fn.functionType = MTLFunctionTypeFragment;
    } else {
        fn.functionType = MTLFunctionTypeKernel;
    }
    return fn;
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)constantValues error:(NSError * _Nullable __autoreleasing *)error {
    (void)constantValues;
    id<MTLFunction> function = [self newFunctionWithName:name];
    if (error) {
        *error = function ? nil : [NSError errorWithDomain:@"IntelXeMTLLibrary" code:12
            userInfo:@{NSLocalizedDescriptionKey: @"The requested function is not present in this library."}];
    }
    return function;
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name
                        constantValues:(MTLFunctionConstantValues *)constantValues
                       pipelineLibrary:(id)pipelineLibrary
                                 error:(NSError * _Nullable __autoreleasing *)error {
    (void)pipelineLibrary;
    return [self newFunctionWithName:name constantValues:constantValues error:error];
}
- (void)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)constantValues completionHandler:(void (^)(id<MTLFunction> _Nullable, NSError * _Nullable))completionHandler {
    NSError *error = nil;
    id<MTLFunction> function = [self newFunctionWithName:name constantValues:constantValues error:&error];
    if (completionHandler) completionHandler(function, error);
}
- (id<MTLFunction>)newFunctionWithDescriptor:(MTLFunctionDescriptor *)descriptor error:(NSError * _Nullable __autoreleasing *)error {
    if (!descriptor || !descriptor.name) {
        if (error) *error = [NSError errorWithDomain:@"IntelXeMTLLibrary" code:12
            userInfo:@{NSLocalizedDescriptionKey: @"Missing function descriptor name."}];
        return nil;
    }
    return [self newFunctionWithName:descriptor.name constantValues:descriptor.constantValues error:error];
}
- (void)newFunctionWithDescriptor:(MTLFunctionDescriptor *)descriptor completionHandler:(void (^)(id<MTLFunction> _Nullable, NSError * _Nullable))completionHandler {
    NSError *error = nil;
    id<MTLFunction> function = [self newFunctionWithDescriptor:descriptor error:&error];
    if (completionHandler) completionHandler(function, error);
}
- (id<MTLFunction>)newIntersectionFunctionWithDescriptor:(MTLIntersectionFunctionDescriptor *)descriptor error:(NSError * _Nullable __autoreleasing *)error {
    return [self newFunctionWithDescriptor:descriptor error:error];
}
- (void)newIntersectionFunctionWithDescriptor:(MTLIntersectionFunctionDescriptor *)descriptor completionHandler:(void (^)(id<MTLFunction> _Nullable, NSError * _Nullable))completionHandler {
    [self newFunctionWithDescriptor:descriptor completionHandler:completionHandler];
}
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLLibrary: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}
@end

@interface IntelXeMTLComputePipelineState : NSObject <MTLComputePipelineState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) IntelXe::Gen12::CompiledGen12Shader computeShader;
@end

@implementation IntelXeMTLComputePipelineState
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 256; }
- (NSUInteger)threadExecutionWidth { return 8; }
- (NSUInteger)staticThreadgroupMemoryLength { return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
@end

@interface IntelXeMTLComputeCommandEncoder : NSObject <MTLComputeCommandEncoder> {
    BOOL _didEndEncoding;
    __strong IntelXeMTLComputePipelineState *_pipeline;
    __strong IntelXeMTLBuffer *_buffers[16];
    NSUInteger _bufferOffsets[16];
    __strong IntelXeMTLTexture *_textures[16];
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, copy) void (^transactionSubmit)(const XePendingTransaction &);
@property (nonatomic, copy) void (^resourceRetain)(id<MTLResource>);
@property (nonatomic, copy) void (^commandFailure)(void);
@property (nonatomic, copy) void (^encoderEnded)(void);
@end

@implementation IntelXeMTLComputeCommandEncoder
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state {
    if ([state isKindOfClass:[IntelXeMTLComputePipelineState class]]) {
        _pipeline = (IntelXeMTLComputePipelineState *)state;
    } else {
        _pipeline = nil;
        if (self.commandFailure) self.commandFailure();
    }
}
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index >= 16U) return;
    if ([buffer isKindOfClass:[IntelXeMTLBuffer class]]) {
        _buffers[index] = (IntelXeMTLBuffer *)buffer;
        _bufferOffsets[index] = offset;
        if (self.resourceRetain) self.resourceRetain(buffer);
    } else {
        _buffers[index] = nil;
        _bufferOffsets[index] = 0U;
    }
}
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (index >= 16U || !bytes || length == 0U || length > (4U * 1024U * 1024U)) return;
    IntelXeMTLBuffer *tmp = [[IntelXeMTLBuffer alloc] initWithDevice:_device
                                                               bytes:bytes
                                                              length:length
                                                             options:MTLResourceStorageModeShared];
    [self setBuffer:tmp offset:0U atIndex:index];
}
- (void)setTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index {
    if (index >= 16U) return;
    if ([texture isKindOfClass:[IntelXeMTLTexture class]]) {
        _textures[index] = (IntelXeMTLTexture *)texture;
        if (self.resourceRetain) self.resourceRetain(texture);
    } else {
        _textures[index] = nil;
    }
}
- (void)setSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index {
    (void)sampler; (void)index;
}
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index {
    (void)length; (void)index;
}
- (void)dispatchThreadgroups:(MTLSize)threadgroupsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    if (!_pipeline || _pipeline.computeShader.euInstructions.empty() || !self.transactionSubmit) {
        return;
    }
    const uint32_t gx = static_cast<uint32_t>(threadgroupsPerGrid.width > 0 ? threadgroupsPerGrid.width : 1);
    const uint32_t gy = static_cast<uint32_t>(threadgroupsPerGrid.height > 0 ? threadgroupsPerGrid.height : 1);
    const uint32_t gz = static_cast<uint32_t>(threadgroupsPerGrid.depth > 0 ? threadgroupsPerGrid.depth : 1);
    const uint32_t tpg = static_cast<uint32_t>(
        (threadsPerThreadgroup.width > 0 ? threadsPerThreadgroup.width : 1) *
        (threadsPerThreadgroup.height > 0 ? threadsPerThreadgroup.height : 1) *
        (threadsPerThreadgroup.depth > 0 ? threadsPerThreadgroup.depth : 1));

    XePendingTransaction tx {};
    tx.isGpgpu = true;
    tx.patchSba = true;

    // 1) Surface State: Binding Table (16 entries @ +0x0000) + 16x 64-byte RENDER_SURFACE_STATE (@ +0x0040)
    tx.surfaceState.assign(0x0440U, 0U);
    uint32_t btCount = 0U;
    for (uint32_t i = 0; i < 16U; ++i) {
        const uint32_t surfOff = 0x0040U + i * 64U;
        std::memcpy(tx.surfaceState.data() + i * 4U, &surfOff, sizeof(uint32_t));
        if (_buffers[i]) {
            const uint64_t va = [_buffers[i] gpuAddress];
            if (va != 0ULL && _bufferOffsets[i] < _buffers[i].length) {
                const uint32_t rem = static_cast<uint32_t>(_buffers[i].length - _bufferOffsets[i]);
                auto st = IntelXe::Gen12::buildBufferSurfaceState(va + _bufferOffsets[i], rem);
                std::memcpy(tx.surfaceState.data() + surfOff, st.dw, sizeof(st.dw));
                btCount = i + 1U;
            }
        }
    }

    // 2) Dynamic State: INTERFACE_DESCRIPTOR_DATA at kInterfaceDescOffset (+0x0400)
    tx.dynamicState.assign(0x0480U, 0U);
    auto idDesc = IntelXe::Gen12::buildInterfaceDescriptorData(
        0ULL, 0U, 0U, btCount > 0U ? btCount : 1U, (tpg + 7U) / 8U);
    std::memcpy(tx.dynamicState.data() + IntelXe::Gen12::kInterfaceDescOffset,
                idDesc.dw, sizeof(idDesc.dw));

    // 3) Instruction Data: compiled Gen12 EU compute ISA
    const auto &isa = _pipeline.computeShader.euInstructions;
    tx.instructionData.resize(isa.size() * sizeof(uint32_t));
    std::memcpy(tx.instructionData.data(), isa.data(), tx.instructionData.size());

    // 4) Commands: STATE_BASE_ADDRESS (patched by kernel Arena) + GPGPU_WALKER + PIPE_CONTROL
    IntelXe::Gen12::Gen12BatchBuilder bb;
    bb.emitStateBaseAddressSized(0x01000000ULL, 16U, 0x01000000ULL,
                                 0x01000000ULL, 16U, 0x01000000ULL, 16U);
    bb.emitGpgpuDispatch(IntelXe::Gen12::kInterfaceDescOffset, 0U, 0U, gx, gy, gz,
                         _pipeline.computeShader.dispatchWidth);
    bb.emitPipeControlFlush(0ULL, 0U);
    tx.commands.assign(bb.data(), bb.data() + bb.dwordCount());

    self.transactionSubmit(tx);
}
- (void)dispatchThreads:(MTLSize)threadsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    const NSUInteger tw = threadsPerThreadgroup.width > 0 ? threadsPerThreadgroup.width : 1;
    const NSUInteger th = threadsPerThreadgroup.height > 0 ? threadsPerThreadgroup.height : 1;
    const NSUInteger td = threadsPerThreadgroup.depth > 0 ? threadsPerThreadgroup.depth : 1;
    MTLSize groups = MTLSizeMake(
        (threadsPerGrid.width + tw - 1U) / tw,
        (threadsPerGrid.height + th - 1U) / th,
        (threadsPerGrid.depth + td - 1U) / td);
    [self dispatchThreadgroups:groups threadsPerThreadgroup:threadsPerThreadgroup];
}
- (uint64_t)globalTraceObjectID { return (uint64_t)(uintptr_t)self; }
- (MTLDispatchType)dispatchType { return MTLDispatchTypeSerial; }
- (void)setBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index < 16U && _buffers[index]) _bufferOffsets[index] = offset;
}
- (void)setBuffers:(const id<MTLBuffer> _Nullable __unsafe_unretained *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range {
    if (!buffers || !offsets) return;
    for (NSUInteger i = 0; i < range.length; ++i) {
        [self setBuffer:buffers[i] offset:offsets[i] atIndex:range.location + i];
    }
}
- (void)setTextures:(const id<MTLTexture> _Nullable __unsafe_unretained *)textures withRange:(NSRange)range {
    if (!textures) return;
    for (NSUInteger i = 0; i < range.length; ++i) {
        [self setTexture:textures[i] atIndex:range.location + i];
    }
}
- (void)setSamplerStates:(const id<MTLSamplerState> _Nullable __unsafe_unretained *)samplers withRange:(NSRange)range {
    (void)samplers; (void)range;
}
- (void)setSamplerState:(id<MTLSamplerState>)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index {
    (void)sampler; (void)lodMinClamp; (void)lodMaxClamp; (void)index;
}
- (void)setSamplerStates:(const id<MTLSamplerState> _Nullable __unsafe_unretained *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range {
    (void)samplers; (void)lodMinClamps; (void)lodMaxClamps; (void)range;
}
- (void)setStageInRegion:(MTLRegion)region { (void)region; }
- (void)setImageblockWidth:(NSUInteger)width height:(NSUInteger)height { (void)width; (void)height; }
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope { (void)scope; }
- (void)memoryBarrierWithResources:(const id<MTLResource> _Nonnull __unsafe_unretained *)resources count:(NSUInteger)count { (void)resources; (void)count; }
- (void)updateFence:(id<MTLFence>)fence { (void)fence; }
- (void)waitForFence:(id<MTLFence>)fence { (void)fence; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { (void)resource; (void)usage; }
- (void)useResources:(const id<MTLResource> _Nonnull __unsafe_unretained *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources; (void)count; (void)usage; }
- (void)useHeap:(id<MTLHeap>)heap { (void)heap; }
- (void)useHeaps:(const id<MTLHeap> _Nonnull __unsafe_unretained *)heaps count:(NSUInteger)count { (void)heaps; (void)count; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup {}
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (void)endEncoding {
    if (_didEndEncoding) return;
    _didEndEncoding = YES;
    if (self.encoderEnded) self.encoderEnded();
}
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLComputeCommandEncoder: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}
@end

// ============================================================================
// IntelXeMTLRenderCommandEncoder
// ============================================================================

@interface IntelXeMTLRenderCommandEncoder : NSObject <MTLRenderCommandEncoder> {
    IntelXe::Gen12::Gen12BatchBuilder _batch;
    __strong IntelXeMTLRenderPipelineState *_pipeline;
    __strong MTLRenderPassDescriptor *_passDesc;
    __strong IntelXeMTLTexture *_colorTarget;
    __strong IntelXeMTLTexture *_fragTextures[8];
    __strong IntelXeMTLSamplerState *_fragSamplers[8];
    __strong id<MTLBuffer> _vertexBuffer;
    NSUInteger _vertexBufferOffset;
    MTLViewport _viewport;
    BOOL _hasViewport;
    MTLScissorRect _scissor;
    BOOL _hasScissor;
    void (^_batchSubmit)(const uint32_t *, size_t);
    void (^_resourceRetain)(id<MTLResource>);
    void (^_postSubmit)(dispatch_block_t);
    void (^_gpuDrawRecorded)(void);
    void (^_commandFailure)(void);
    void (^_encoderEnded)(void);
    BOOL _didEndEncoding;
    BOOL _encodingFailed;
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithDevice:(id<MTLDevice>)device
                    descriptor:(MTLRenderPassDescriptor *)descriptor
                   batchSubmit:(void (^)(const uint32_t *, size_t))batchSubmit
                 resourceRetain:(void (^)(id<MTLResource>))resourceRetain
                     postSubmit:(void (^)(dispatch_block_t))postSubmit
                 gpuDrawRecorded:(void (^)(void))gpuDrawRecorded
                 commandFailure:(void (^)(void))commandFailure
                    encoderEnded:(void (^)(void))encoderEnded;
- (const IntelXe::Gen12::Gen12BatchBuilder &)batchBuilder;
- (void)markUnsupported;
@end

@implementation IntelXeMTLRenderCommandEncoder

- (void)markUnsupported {
    _encodingFailed = YES;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device
                    descriptor:(MTLRenderPassDescriptor *)descriptor
                   batchSubmit:(void (^)(const uint32_t *, size_t))batchSubmit
                 resourceRetain:(void (^)(id<MTLResource>))resourceRetain
                     postSubmit:(void (^)(dispatch_block_t))postSubmit
                 gpuDrawRecorded:(void (^)(void))gpuDrawRecorded
                 commandFailure:(void (^)(void))commandFailure
                    encoderEnded:(void (^)(void))encoderEnded {
    self = [super init];
    if (self) {
        _device = device;
        _passDesc = descriptor;
        _batchSubmit = [batchSubmit copy];
        _resourceRetain = [resourceRetain copy];
        _postSubmit = [postSubmit copy];
        _gpuDrawRecorded = [gpuDrawRecorded copy];
        _commandFailure = [commandFailure copy];
        _encoderEnded = [encoderEnded copy];
        _batch.emitPipelineSelect3D();
        uint32_t w = 1920U, h = 1080U;
        if (descriptor && descriptor.colorAttachments[0].texture) {
            MTLRenderPassColorAttachmentDescriptor *attachment = descriptor.colorAttachments[0];
            id<MTLTexture> tex = attachment.texture;
            const BOOL supportedTarget =
                [tex isKindOfClass:[IntelXeMTLTexture class]] &&
                ((IntelXeMTLTexture *)tex).isBGRA8RenderTarget &&
                tex.width > 0U && tex.height > 0U &&
                tex.width <= 16384U && tex.height <= 16384U &&
                attachment.resolveTexture == nil &&
                attachment.storeAction == MTLStoreActionStore;
            if (supportedTarget) {
                _colorTarget = (IntelXeMTLTexture *)tex;
                w = static_cast<uint32_t>(tex.width);
                h = static_cast<uint32_t>(tex.height);
                if (_resourceRetain) _resourceRetain(_colorTarget);
                if (attachment.loadAction == MTLLoadActionClear) {
                    [_colorTarget clearWithColor:attachment.clearColor];
                }
            } else {
                [self markUnsupported];
            }
        } else {
            [self markUnsupported];
        }
        if (descriptor) {
            for (NSUInteger i = 1U; i < 8U; ++i) {
                if (descriptor.colorAttachments[i].texture ||
                    descriptor.colorAttachments[i].resolveTexture) {
                    [self markUnsupported];
                    break;
                }
            }
            if (descriptor.depthAttachment.texture || descriptor.stencilAttachment.texture ||
                descriptor.renderTargetArrayLength > 1U) {
                [self markUnsupported];
            }
        }
        _viewport = (MTLViewport){0.0, 0.0, (double)w, (double)h, 0.0, 1.0};
        _hasViewport = YES;
        _batch.emitViewportAndRasterDefaults(w, h);
    }
    return self;
}

- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipelineState {
    if (![pipelineState isKindOfClass:[IntelXeMTLRenderPipelineState class]]) {
        _pipeline = nil;
        [self markUnsupported];
        return;
    }

    _pipeline = (IntelXeMTLRenderPipelineState *)pipelineState;

    // The current bring-up compiler supports the built-in Tiger Lake VS and
    // two built-in PS variants. Their code is uploaded by
    // ensureRcs3DStateHeapInitialized before this encoder is created.
    const uint32_t psKernelOffset =
        (_pipeline.fragmentShader.kind == IntelXe::Gen12::BuiltinShaderKind::TexturedQuadPS ||
         _pipeline.fragmentShader.kind == IntelXe::Gen12::BuiltinShaderKind::AlphaCompositePS)
            ? IntelXe::Gen12::kPsCompositeKernelOffset
            : IntelXe::Gen12::kPsSolidKernelOffset;
    _batch.emitShaderStages(IntelXe::Gen12::kVsKernelOffset,
                            psKernelOffset,
                            true);
}

- (void)setViewport:(MTLViewport)viewport {
    _viewport = viewport;
    _hasViewport = YES;
}
- (void)setScissorRect:(MTLScissorRect)rect {
    _scissor = rect;
    _hasScissor = YES;
}
- (void)setCullMode:(MTLCullMode)cullMode {
    uint32_t gen12Cull = 1U; // NONE
    if (cullMode == MTLCullModeFront) gen12Cull = 2U;
    else if (cullMode == MTLCullModeBack) gen12Cull = 3U;
    _batch.emitRasterState(gen12Cull, false, false);
}
- (void)setFrontFacingWinding:(MTLWinding)frontFacingWinding {
    _batch.emitRasterState(1U, frontFacingWinding == MTLWindingClockwise, false);
}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)depthStencilState {
    if ([depthStencilState isKindOfClass:[IntelXeMTLDepthStencilState class]]) {
        IntelXeMTLDepthStencilState *ds = (IntelXeMTLDepthStencilState *)depthStencilState;
        const bool testEnable = (ds.depthCompareFunction != MTLCompareFunctionAlways);
        _batch.emitDepthStencilState(testEnable, ds.depthWriteEnabled,
                                     static_cast<uint32_t>(ds.depthCompareFunction));
    }
}
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (!buffer && index == 0U) {
        _vertexBuffer = nil;
        _vertexBufferOffset = 0U;
        return;
    }
    if (index != 0U || offset >= buffer.length || (offset & 3U) != 0U ||
        ![buffer isKindOfClass:[IntelXeMTLBuffer class]]) {
        _vertexBuffer = nil;
        _vertexBufferOffset = 0U;
        [self markUnsupported];
        return;
    }
    _vertexBuffer = buffer;
    _vertexBufferOffset = offset;
    if (_resourceRetain) {
        _resourceRetain(buffer);
    }
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (!bytes || length == 0U || length > (4U * 1024U * 1024U) || index != 0U) {
        _vertexBuffer = nil;
        _vertexBufferOffset = 0U;
        [self markUnsupported];
        return;
    }
    IntelXeMTLBuffer *transient =
        [[IntelXeMTLBuffer alloc] initWithDevice:_device
                                           bytes:bytes
                                          length:length
                                         options:MTLResourceStorageModeShared];
    [self setVertexBuffer:transient offset:0U atIndex:index];
}

- (void)setVertexBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index != 0U || !_vertexBuffer || offset >= _vertexBuffer.length ||
        (offset & 3U) != 0U) {
        [self markUnsupported];
        return;
    }
    _vertexBufferOffset = offset;
}

- (void)setVertexBuffers:(const id<MTLBuffer>[])buffers
                 offsets:(const NSUInteger[])offsets
               withRange:(NSRange)range {
    if (!buffers || !offsets || range.location != 0U || range.length != 1U) {
        [self markUnsupported];
        return;
    }
    [self setVertexBuffer:buffers[0] offset:offsets[0] atIndex:0U];
}

- (void)setBlendColorRed:(float)red green:(float)green blue:(float)blue alpha:(float)alpha {
    (void)red; (void)green; (void)blue; (void)alpha;
}

- (void)setDepthBias:(float)depthBias slopeScale:(float)slopeScale clamp:(float)clamp {
    if (depthBias != 0.0f || slopeScale != 0.0f || clamp != 0.0f) [self markUnsupported];
}

- (void)setStencilReferenceValue:(uint32_t)referenceValue {
    if (referenceValue != 0U) [self markUnsupported];
}

- (void)setStencilFrontReferenceValue:(uint32_t)frontReferenceValue
                   backReferenceValue:(uint32_t)backReferenceValue {
    if (frontReferenceValue != 0U || backReferenceValue != 0U) [self markUnsupported];
}

- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset {
    (void)offset;
    if (mode != MTLVisibilityResultModeDisabled) [self markUnsupported];
}

- (void)setTriangleFillMode:(MTLTriangleFillMode)fillMode {
    _batch.emitRasterState(1U, false, fillMode == MTLTriangleFillModeLines);
}

- (void)setDepthClipMode:(MTLDepthClipMode)depthClipMode {
    (void)depthClipMode;
}

- (void)setColorStoreAction:(MTLStoreAction)storeAction atIndex:(NSUInteger)colorAttachmentIndex {
    (void)storeAction; (void)colorAttachmentIndex;
}

- (void)setDepthStoreAction:(MTLStoreAction)storeAction {
    (void)storeAction;
}

- (void)setStencilStoreAction:(MTLStoreAction)storeAction {
    (void)storeAction;
}

- (void)setColorStoreActionOptions:(MTLStoreActionOptions)storeActionOptions
                           atIndex:(NSUInteger)colorAttachmentIndex {
    (void)storeActionOptions; (void)colorAttachmentIndex;
}

- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)storeActionOptions {
    (void)storeActionOptions;
}

- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)storeActionOptions {
    (void)storeActionOptions;
}

- (void)setVertexAmplificationCount:(NSUInteger)count
                       viewMappings:(const MTLVertexAmplificationViewMapping *)viewMappings {
    (void)count; (void)viewMappings;
}
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    (void)offset; (void)index;
    if (buffer && _resourceRetain) _resourceRetain(buffer);
}

- (void)setFragmentBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index {
    (void)offset; (void)index;
}

- (void)setVertexTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index {
    (void)index;
    if (texture) [self markUnsupported];
}

- (void)setVertexTextures:(const id<MTLTexture>[])textures withRange:(NSRange)range {
    if (!textures || range.location != 0U || range.length > 1U) {
        [self markUnsupported];
        return;
    }
    if (range.length == 1U && textures[0]) [self markUnsupported];
}

- (void)setVertexSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index {
    (void)index;
    if (sampler) [self markUnsupported];
}

- (void)setVertexSamplerStates:(const id<MTLSamplerState>[])samplers withRange:(NSRange)range {
    if (!samplers || range.location != 0U || range.length > 1U) {
        [self markUnsupported];
        return;
    }
    if (range.length == 1U && samplers[0]) [self markUnsupported];
}
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    (void)bytes; (void)index;
    if (length > 0U) [self markUnsupported];
}
- (void)setFragmentTextures:(const id<MTLTexture>[])textures withRange:(NSRange)range {
    if (!textures || range.location != 0U || range.length != 1U) {
        [self markUnsupported];
        return;
    }
    [self setFragmentTexture:textures[0] atIndex:0U];
}

- (void)setFragmentSamplerStates:(const id<MTLSamplerState>[])samplers withRange:(NSRange)range {
    if (!samplers || range.location != 0U || range.length != 1U) {
        [self markUnsupported];
        return;
    }
    [self setFragmentSamplerState:samplers[0] atIndex:0U];
}

- (void)setFragmentSamplerState:(id<MTLSamplerState>)sampler
                   lodMinClamp:(float)lodMinClamp
                   lodMaxClamp:(float)lodMaxClamp
                        atIndex:(NSUInteger)index {
    if (lodMinClamp > 0.0f || lodMaxClamp < 0.0f) {
        [self markUnsupported];
        return;
    }
    [self setFragmentSamplerState:sampler atIndex:index];
}

- (void)setFragmentSamplerStates:(const id<MTLSamplerState>[])samplers
                    lodMinClamps:(const float[])lodMinClamps
                    lodMaxClamps:(const float[])lodMaxClamps
                       withRange:(NSRange)range {
    if (!samplers || !lodMinClamps || !lodMaxClamps ||
        range.location != 0U || range.length != 1U ||
        lodMinClamps[0] > 0.0f || lodMaxClamps[0] < 0.0f) {
        [self markUnsupported];
        return;
    }
    [self setFragmentSamplerState:samplers[0] atIndex:0U];
}

- (void)setVertexSamplerState:(id<MTLSamplerState>)sampler
                 lodMinClamp:(float)lodMinClamp
                 lodMaxClamp:(float)lodMaxClamp
                      atIndex:(NSUInteger)index {
    (void)lodMinClamp; (void)lodMaxClamp; (void)index;
    if (sampler) [self markUnsupported];
}

- (void)setVertexSamplerStates:(const id<MTLSamplerState>[])samplers
                  lodMinClamps:(const float[])lodMinClamps
                  lodMaxClamps:(const float[])lodMaxClamps
                     withRange:(NSRange)range {
    (void)lodMinClamps; (void)lodMaxClamps;
    if (!samplers || range.location != 0U || range.length > 1U) {
        [self markUnsupported];
        return;
    }
    if (range.length == 1U && samplers[0]) [self markUnsupported];
}

- (void)setFragmentBuffers:(const id<MTLBuffer>[])buffers
                   offsets:(const NSUInteger[])offsets
                 withRange:(NSRange)range {
    (void)offsets;
    if (!buffers || range.location != 0U || range.length != 1U) {
        [self markUnsupported];
        return;
    }
    if (buffers[0]) [self markUnsupported];
}

- (void)setFragmentTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index {
    if (index != 0U) {
        [self markUnsupported];
        return;
    }
    _fragTextures[index] = [texture isKindOfClass:[IntelXeMTLTexture class]]
        ? (IntelXeMTLTexture *)texture : nil;
    if (texture && (!_fragTextures[index] ||
        _fragTextures[index].textureType != MTLTextureType2D ||
        _fragTextures[index].mipmapLevelCount != 1U ||
        _fragTextures[index].sampleCount != 1U ||
        _fragTextures[index].pixelFormat != MTLPixelFormatBGRA8Unorm)) {
        [self markUnsupported];
        return;
    }
    if (_fragTextures[index] && _resourceRetain) {
        _resourceRetain(_fragTextures[index]);
    }
}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index {
    if (index != 0U) {
        [self markUnsupported];
        return;
    }
    _fragSamplers[index] = [sampler isKindOfClass:[IntelXeMTLSamplerState class]]
        ? (IntelXeMTLSamplerState *)sampler : nil;
    if (sampler && (!_fragSamplers[index] || !_fragSamplers[index].supported)) {
        [self markUnsupported];
    }
}

- (BOOL)compositeTexture:(IntelXeMTLTexture *)src
                  intoTarget:(IntelXeMTLTexture *)dst
                      sampler:(IntelXeMTLSamplerState *)sampler
                     viewport:(MTLViewport)viewport
               alphaComposite:(BOOL)alphaComposite {

    if (!src || !dst || [src sharesIOSurface:dst] || [src aliasesTexture:dst]) return NO;
    NSUInteger dstBpr = 0, dstBpp = 0, srcBpr = 0, srcBpp = 0;
    uint8_t *dstBase = [dst lockPixelBase:NO bytesPerRow:&dstBpr bytesPerPixel:&dstBpp];
    uint8_t *srcBase = [src lockPixelBase:YES bytesPerRow:&srcBpr bytesPerPixel:&srcBpp];
    BOOL compositeOk = dstBase && srcBase && dstBpp == 4U && srcBpp == 4U &&
        src.width > 0U && src.height > 0U && dst.width > 0U && dst.height > 0U &&
        src.width <= (SIZE_MAX / 4U) && dst.width <= (SIZE_MAX / 4U) &&
        srcBpr >= src.width * 4U && dstBpr >= dst.width * 4U;
    if (compositeOk) {
        NSUInteger dstW = dst.width, dstH = dst.height;
        NSUInteger srcW = src.width, srcH = src.height;
        NSUInteger vx = (NSUInteger)fmax(0.0, viewport.originX);
        NSUInteger vy = (NSUInteger)fmax(0.0, viewport.originY);
        NSUInteger vw = (NSUInteger)fmax(1.0, viewport.width);
        NSUInteger vh = (NSUInteger)fmax(1.0, viewport.height);
        if (vx < dstW && vy < dstH) {
            if (vx + vw > dstW) vw = dstW - vx;
            if (vy + vh > dstH) vh = dstH - vy;
            const MTLSamplerMinMagFilter activeFilter =
                (srcW > vw || srcH > vh)
                    ? (sampler ? sampler.minFilter : MTLSamplerMinMagFilterNearest)
                    : (sampler ? sampler.magFilter : MTLSamplerMinMagFilterNearest);
            const BOOL linear = activeFilter == MTLSamplerMinMagFilterLinear;
            const auto toAddressMode = [](MTLSamplerAddressMode mode) {
                using IntelXe::TextureSampling::AddressMode;
                switch (mode) {
                    case MTLSamplerAddressModeClampToZero: return AddressMode::ClampToZero;
                    case MTLSamplerAddressModeClampToBorderColor: return AddressMode::ClampToBorderColor;
                    case MTLSamplerAddressModeRepeat: return AddressMode::Repeat;
                    case MTLSamplerAddressModeMirrorRepeat: return AddressMode::MirrorRepeat;
                    case MTLSamplerAddressModeMirrorClampToEdge: return AddressMode::MirrorClampToEdge;
                    case MTLSamplerAddressModeClampToEdge:
                    default: return AddressMode::ClampToEdge;
                }
            };
            const auto sMode = toAddressMode(sampler ? sampler.sAddressMode : MTLSamplerAddressModeClampToEdge);
            const auto tMode = toAddressMode(sampler ? sampler.tAddressMode : MTLSamplerAddressModeClampToEdge);
            for (NSUInteger y = 0; y < vh; ++y) {
                uint32_t *drow = (uint32_t *)(dstBase + (vy + y) * dstBpr) + vx;
                const double v = (static_cast<double>(y) + 0.5) / static_cast<double>(vh);
                for (NSUInteger x = 0; x < vw; ++x) {
                    const double u = (static_cast<double>(x) + 0.5) / static_cast<double>(vw);
                    uint32_t sp = IntelXe::TextureSampling::sample(
                        srcBase, srcBpr, srcW, srcH, u, v,
                        linear ? IntelXe::TextureSampling::Filter::Linear
                               : IntelXe::TextureSampling::Filter::Nearest,
                        sMode, tMode);
                    if (!alphaComposite) {
                        drow[x] = sp;
                        continue;
                    }
                    drow[x] = IntelXe::TextureSampling::sourceOverStraightAlpha(sp, drow[x]);
                }
            }
        } else {
            compositeOk = NO;
        }
    }
    [src unlockPixelBase:YES];
    [dst unlockPixelBase:NO];
    return compositeOk;
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount
         instanceCount:(NSUInteger)instanceCount {
    // The kernel-side RCS validator intentionally exposes one tested draw
    // shape while the EU pipeline is being brought up: a single triangle.
    // Reject other topologies and draw dimensions before emitting any packets.
    if (_encodingFailed) return;
    if (!_pipeline || primitiveType != MTLPrimitiveTypeTriangle ||
        vertexStart != 0U || vertexCount != 3U || instanceCount != 1U) {
        [self markUnsupported];
        return;
    }
    constexpr uint32_t gen12Topo = 4U; // 3DPRIM_TRILIST

    if (_vertexBuffer) {
        IntelXeMTLBuffer *buffer = (IntelXeMTLBuffer *)_vertexBuffer;
        const uint64_t baseGpuVa = [buffer gpuAddress];
        if (baseGpuVa == 0ULL || _vertexBufferOffset > buffer.length ||
            baseGpuVa > (UINT64_MAX - _vertexBufferOffset)) {
            [self markUnsupported];
            return;
        }
        const NSUInteger availableBytes = buffer.length - _vertexBufferOffset;
        const uint64_t firstByte = static_cast<uint64_t>(vertexStart) * 16ULL;
        const uint64_t drawBytes = static_cast<uint64_t>(vertexCount) * 16ULL;
        if (firstByte > availableBytes || drawBytes > (availableBytes - firstByte) ||
            availableBytes > UINT32_MAX) {
            [self markUnsupported];
            return;
        }
        _batch.emitVertexBuffers(baseGpuVa + _vertexBufferOffset, 16U,
                                 static_cast<uint32_t>(availableBytes));
        _batch.emitVertexElementsFloat4();
    } else if (vertexStart > 3U || vertexCount > (3U - vertexStart)) {
        // The built-in fallback buffer contains exactly three float4 vertices.
        [self markUnsupported];
        return;
    }

    const auto shaderKind = _pipeline.fragmentShader.kind;
    const BOOL texturedPath =
        shaderKind == IntelXe::Gen12::BuiltinShaderKind::TexturedQuadPS ||
        shaderKind == IntelXe::Gen12::BuiltinShaderKind::AlphaCompositePS;
    if (texturedPath) {
        // This prototype's texture path is a CPU fallback executed only after
        // the RCS fence. Do not emit the current placeholder PS kernel: it
        // writes a solid diagnostic color and would destroy the destination.
        if (!_fragTextures[0] || !_colorTarget ||
            [_fragTextures[0] sharesIOSurface:_colorTarget] ||
            [_fragTextures[0] aliasesTexture:_colorTarget] || _vertexBuffer || primitiveType != MTLPrimitiveTypeTriangle ||
            vertexStart != 0U || vertexCount != 3U || instanceCount != 1U ||
            !_postSubmit) {
            [self markUnsupported];
            return;
        }
        IntelXeMTLTexture *source = _fragTextures[0];
        IntelXeMTLTexture *target = _colorTarget;
        IntelXeMTLSamplerState *sampler = _fragSamplers[0];
        const MTLViewport viewport = _viewport;
        const BOOL alphaComposite =
            shaderKind == IntelXe::Gen12::BuiltinShaderKind::AlphaCompositePS;
        _postSubmit(^{
            if (![self compositeTexture:source intoTarget:target sampler:sampler
                               viewport:viewport alphaComposite:alphaComposite]) {
                [self markUnsupported];
            }
        });
        return;
    }

    if (_gpuDrawRecorded) _gpuDrawRecorded();
    _batch.emitDrawPrimitive(static_cast<uint32_t>(vertexCount),
                             static_cast<uint32_t>(instanceCount),
                             static_cast<uint32_t>(vertexStart), gen12Topo);
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(id<MTLBuffer>)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset
                instanceCount:(NSUInteger)instanceCount
                   baseVertex:(NSInteger)baseVertex
                 baseInstance:(NSUInteger)baseInstance {
    (void)baseInstance;
    if (!_pipeline || indexCount == 0U || instanceCount == 0U ||
        ![indexBuffer isKindOfClass:[IntelXeMTLBuffer class]] ||
        indexBufferOffset >= indexBuffer.length) {
        [self markUnsupported];
        return;
    }
    IntelXeMTLBuffer *ib = (IntelXeMTLBuffer *)indexBuffer;
    const uint64_t ibVa = [ib gpuAddress];
    if (ibVa == 0ULL || ibVa > (UINT64_MAX - indexBufferOffset)) {
        [self markUnsupported];
        return;
    }
    if (_resourceRetain) _resourceRetain(ib);

    uint32_t gen12Topo = 4U; // 3DPRIM_TRILIST
    if (primitiveType == MTLPrimitiveTypePoint) gen12Topo = 1U;
    else if (primitiveType == MTLPrimitiveTypeLine) gen12Topo = 2U;
    else if (primitiveType == MTLPrimitiveTypeLineStrip) gen12Topo = 3U;
    else if (primitiveType == MTLPrimitiveTypeTriangleStrip) gen12Topo = 5U;

    if (_vertexBuffer) {
        IntelXeMTLBuffer *vb = (IntelXeMTLBuffer *)_vertexBuffer;
        const uint64_t vbVa = [vb gpuAddress];
        if (vbVa != 0ULL && _vertexBufferOffset < vb.length) {
            _batch.emitVertexBuffers(vbVa + _vertexBufferOffset, 16U,
                                     static_cast<uint32_t>(vb.length - _vertexBufferOffset));
            _batch.emitVertexElementsFloat4();
        }
    }

    const bool isU32 = (indexType == MTLIndexTypeUInt32);
    _batch.emitIndexBuffer(ibVa + indexBufferOffset,
                           static_cast<uint32_t>(ib.length - indexBufferOffset), isU32);
    if (_gpuDrawRecorded) _gpuDrawRecorded();
    _batch.emitDrawIndexedPrimitive(static_cast<uint32_t>(indexCount),
                                    static_cast<uint32_t>(instanceCount),
                                    0U, static_cast<int32_t>(baseVertex), gen12Topo);
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(id<MTLBuffer>)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset {
    [self drawIndexedPrimitives:primitiveType indexCount:indexCount indexType:indexType
                    indexBuffer:indexBuffer indexBufferOffset:indexBufferOffset
                  instanceCount:1U baseVertex:0 baseInstance:0U];
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(id<MTLBuffer>)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset
                instanceCount:(NSUInteger)instanceCount {
    [self drawIndexedPrimitives:primitiveType indexCount:indexCount indexType:indexType
                    indexBuffer:indexBuffer indexBufferOffset:indexBufferOffset
                  instanceCount:instanceCount baseVertex:0 baseInstance:0U];
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(id<MTLBuffer>)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset
               indirectBuffer:(id<MTLBuffer>)indirectBuffer
         indirectBufferOffset:(NSUInteger)indirectBufferOffset {
    (void)primitiveType; (void)indexCount; (void)indexType; (void)indexBuffer;
    (void)indexBufferOffset; (void)indirectBuffer; (void)indirectBufferOffset;
    [self markUnsupported];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount
         instanceCount:(NSUInteger)instanceCount
          baseInstance:(NSUInteger)baseInstance {
    if (baseInstance != 0U) {
        [self markUnsupported];
        return;
    }
    [self drawPrimitives:primitiveType vertexStart:vertexStart
              vertexCount:vertexCount instanceCount:instanceCount];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
        indirectBuffer:(id<MTLBuffer>)indirectBuffer
  indirectBufferOffset:(NSUInteger)indirectBufferOffset {
    (void)primitiveType; (void)indirectBuffer; (void)indirectBufferOffset;
    [self markUnsupported];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount {
    [self drawPrimitives:primitiveType vertexStart:vertexStart vertexCount:vertexCount instanceCount:1];
}

- (void)endEncoding {
    if (_didEndEncoding) {
        return;
    }
    _didEndEncoding = YES;
    if (_encoderEnded) _encoderEnded();
    _encoderEnded = nil;
    if (_encodingFailed) {
        _batchSubmit = nil;
        _postSubmit = nil;
        _resourceRetain = nil;
        _gpuDrawRecorded = nil;
        _commandFailure = nil;
        return;
    }
    _batch.emitPipeControlFlush(0ULL, 0U);
    _batch.emitBatchEnd();

    // The encoder owns the commands it records; forward them only when encoding
    // is complete so the command buffer submits the actual draw stream.
    if (_batchSubmit && _batch.dwordCount() > 0U) {
        _batchSubmit(_batch.data(), _batch.dwordCount());
    }
    _batchSubmit = nil;
    _postSubmit = nil;
    _resourceRetain = nil;
    _gpuDrawRecorded = nil;
}

- (const IntelXe::Gen12::Gen12BatchBuilder &)batchBuilder {
    return _batch;
}

- (void)memoryBarrierWithScope:(MTLBarrierScope)scope
                   afterStages:(MTLRenderStages)after
                  beforeStages:(MTLRenderStages)before {
    (void)scope; (void)after; (void)before;
}
- (void)memoryBarrierWithResources:(const id<MTLResource> _Nonnull * _Nonnull)resources
                             count:(NSUInteger)count
                       afterStages:(MTLRenderStages)after
                      beforeStages:(MTLRenderStages)before {
    (void)resources; (void)count; (void)after; (void)before;
}
- (void)updateFence:(id<MTLFence>)fence afterStages:(MTLRenderStages)stages { (void)fence; (void)stages; }
- (void)waitForFence:(id<MTLFence>)fence beforeStages:(MTLRenderStages)stages { (void)fence; (void)stages; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { (void)resource; (void)usage; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages { (void)resource; (void)usage; (void)stages; }
- (void)useResources:(const id<MTLResource> _Nonnull * _Nonnull)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources; (void)count; (void)usage; }
- (void)useResources:(const id<MTLResource> _Nonnull * _Nonnull)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages { (void)resources; (void)count; (void)usage; (void)stages; }
- (void)useHeap:(id<MTLHeap>)heap { (void)heap; }
- (void)useHeap:(id<MTLHeap>)heap stages:(MTLRenderStages)stages { (void)heap; (void)stages; }
- (void)useHeaps:(const id<MTLHeap> _Nonnull * _Nonnull)heaps count:(NSUInteger)count { (void)heaps; (void)count; }
- (void)useHeaps:(const id<MTLHeap> _Nonnull * _Nonnull)heaps count:(NSUInteger)count stages:(MTLRenderStages)stages { (void)heaps; (void)count; (void)stages; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup {}
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (uint64_t)globalTraceObjectID { return (uint64_t)(uintptr_t)self; }
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLRenderCommandEncoder: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}

@end

// ============================================================================
// IntelXeMTLBlitCommandEncoder
// ============================================================================

@interface IntelXeMTLBlitCommandEncoder : NSObject <MTLBlitCommandEncoder> {
    IntelXe::Gen12::Gen12BatchBuilder _batch;
    BOOL _didEndEncoding;
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, copy) void (^commandFailure)(void);
@property (nonatomic, copy) BOOL (^operationSubmit)(dispatch_block_t);
@property (nonatomic, copy) void (^encoderEnded)(void);
- (instancetype)initWithDevice:(id<MTLDevice>)device;
@end

@implementation IntelXeMTLBlitCommandEncoder

- (instancetype)initWithDevice:(id<MTLDevice>)device {
    self = [super init];
    if (self) {
        _device = device;
    }
    return self;
}

- (void)fillBuffer:(id<MTLBuffer>)buffer range:(NSRange)range value:(uint8_t)value {
    if (!buffer || !buffer.contents || range.location > buffer.length ||
        range.length > (buffer.length - range.location)) {
        if (self.commandFailure) self.commandFailure();
        return;
    }
    if (range.length == 0U) return;
    dispatch_block_t operation = ^{
        memset((uint8_t *)buffer.contents + range.location, value, range.length);
    };
    if (self.operationSubmit && !self.operationSubmit(operation)) return;
    if (!self.operationSubmit) operation();
}

- (void)copyFromBuffer:(id<MTLBuffer>)sourceBuffer
          sourceOffset:(NSUInteger)sourceOffset
              toBuffer:(id<MTLBuffer>)destinationBuffer
     destinationOffset:(NSUInteger)destinationOffset
                  size:(NSUInteger)size {
    if (!sourceBuffer || !destinationBuffer ||
        !sourceBuffer.contents || !destinationBuffer.contents ||
        sourceOffset > sourceBuffer.length ||
        size > (sourceBuffer.length - sourceOffset) ||
        destinationOffset > destinationBuffer.length ||
        size > (destinationBuffer.length - destinationOffset)) {
        if (self.commandFailure) self.commandFailure();
        return;
    }
    if (size == 0U) return;
    dispatch_block_t operation = ^{
        memmove((uint8_t *)destinationBuffer.contents + destinationOffset,
                (const uint8_t *)sourceBuffer.contents + sourceOffset,
                size);
    };
    if (self.operationSubmit && !self.operationSubmit(operation)) return;
    if (!self.operationSubmit) operation();
}

- (void)copyFromTexture:(id<MTLTexture>)sourceTexture toTexture:(id<MTLTexture>)destinationTexture {
    if (!sourceTexture || !destinationTexture ||
        sourceTexture.width != destinationTexture.width ||
        sourceTexture.height != destinationTexture.height) {
        if (self.commandFailure) self.commandFailure();
        return;
    }
    const MTLOrigin origin = {0U, 0U, 0U};
    const MTLSize size = {sourceTexture.width, sourceTexture.height, 1U};
    [self copyFromTexture:sourceTexture sourceSlice:0U sourceLevel:0U
             sourceOrigin:origin sourceSize:size toTexture:destinationTexture
          destinationSlice:0U destinationLevel:0U destinationOrigin:origin];
}

- (void)copyFromTexture:(id<MTLTexture>)sourceTexture
            sourceSlice:(NSUInteger)sourceSlice
            sourceLevel:(NSUInteger)sourceLevel
              toTexture:(id<MTLTexture>)destinationTexture
       destinationSlice:(NSUInteger)destinationSlice
       destinationLevel:(NSUInteger)destinationLevel {
    if (!sourceTexture || !destinationTexture ||
        sourceTexture.width != destinationTexture.width ||
        sourceTexture.height != destinationTexture.height) {
        if (self.commandFailure) self.commandFailure();
        return;
    }
    const MTLOrigin origin = {0U, 0U, 0U};
    const MTLSize size = {sourceTexture.width, sourceTexture.height, 1U};
    [self copyFromTexture:sourceTexture sourceSlice:sourceSlice sourceLevel:sourceLevel
             sourceOrigin:origin sourceSize:size toTexture:destinationTexture
          destinationSlice:destinationSlice destinationLevel:destinationLevel
         destinationOrigin:origin];
}

- (void)performTextureCopyFrom:(IntelXeMTLTexture *)src
                         sourceOrigin:(MTLOrigin)sourceOrigin
                           sourceSize:(MTLSize)sourceSize
                               toDest:(IntelXeMTLTexture *)dst
                    destinationOrigin:(MTLOrigin)destinationOrigin {
    NSUInteger sBpr = 0U, sBpp = 0U, dBpr = 0U, dBpp = 0U;
    const BOOL sameTexture = [src aliasesTexture:dst];
    uint8_t *sBase = [src lockPixelBase:sameTexture ? NO : YES
                            bytesPerRow:&sBpr bytesPerPixel:&sBpp];
    uint8_t *dBase = sameTexture ? sBase
        : [dst lockPixelBase:NO bytesPerRow:&dBpr bytesPerPixel:&dBpp];
    if (sameTexture) { dBpr = sBpr; dBpp = sBpp; }

    BOOL copyOk = sBase && dBase && src.pixelFormat == dst.pixelFormat &&
        sBpp > 0U && sBpp == dBpp &&
        src.width <= (SIZE_MAX / sBpp) && dst.width <= (SIZE_MAX / dBpp) &&
        sBpr >= src.width * sBpp && dBpr >= dst.width * dBpp &&
        sourceSize.width <= (SIZE_MAX / sBpp);
    if (copyOk) {
        const NSUInteger rowBytes = sourceSize.width * sBpp;
        const BOOL reverseRows = sameTexture &&
            destinationOrigin.y > sourceOrigin.y &&
            destinationOrigin.y < sourceOrigin.y + sourceSize.height;
        for (NSUInteger row = 0; row < sourceSize.height; ++row) {
            const NSUInteger y = reverseRows ? (sourceSize.height - 1U - row) : row;
            const uint8_t *sp = sBase + (sourceOrigin.y + y) * sBpr + sourceOrigin.x * sBpp;
            uint8_t *dp = dBase + (destinationOrigin.y + y) * dBpr + destinationOrigin.x * dBpp;
            memmove(dp, sp, rowBytes);
        }
    } else if (self.commandFailure) {
        self.commandFailure();
    }
    if (!sameTexture && dBase) [dst unlockPixelBase:NO];
    if (sBase) [src unlockPixelBase:sameTexture ? NO : YES];
}

- (void)copyFromTexture:(id<MTLTexture>)sourceTexture
            sourceSlice:(NSUInteger)sourceSlice
            sourceLevel:(NSUInteger)sourceLevel
           sourceOrigin:(MTLOrigin)sourceOrigin
             sourceSize:(MTLSize)sourceSize
              toTexture:(id<MTLTexture>)destinationTexture
       destinationSlice:(NSUInteger)destinationSlice
       destinationLevel:(NSUInteger)destinationLevel
      destinationOrigin:(MTLOrigin)destinationOrigin {
    if (_didEndEncoding) {
        if (self.commandFailure) self.commandFailure();
        return;
    }
    if (sourceSlice != 0U || sourceLevel != 0U ||
        destinationSlice != 0U || destinationLevel != 0U ||
        ![sourceTexture isKindOfClass:[IntelXeMTLTexture class]] ||
        ![destinationTexture isKindOfClass:[IntelXeMTLTexture class]]) {
        if (self.commandFailure) self.commandFailure();
        return;
    }
    IntelXeMTLTexture *src = (IntelXeMTLTexture *)sourceTexture;
    IntelXeMTLTexture *dst = (IntelXeMTLTexture *)destinationTexture;
    if (sourceOrigin.z != 0U || destinationOrigin.z != 0U || sourceSize.depth != 1U ||
        sourceOrigin.x > src.width || sourceOrigin.y > src.height ||
        sourceSize.width > (src.width - sourceOrigin.x) ||
        sourceSize.height > (src.height - sourceOrigin.y) ||
        destinationOrigin.x > dst.width || destinationOrigin.y > dst.height ||
        sourceSize.width > (dst.width - destinationOrigin.x) ||
        sourceSize.height > (dst.height - destinationOrigin.y) ||
        ([src sharesIOSurface:dst] && ![src aliasesTexture:dst])) {
        if (self.commandFailure) self.commandFailure();
        return;
    }
    if (sourceSize.width == 0U || sourceSize.height == 0U) return;
    dispatch_block_t operation = ^{
        [self performTextureCopyFrom:src sourceOrigin:sourceOrigin sourceSize:sourceSize
                               toDest:dst destinationOrigin:destinationOrigin];
    };
    if (self.operationSubmit && !self.operationSubmit(operation)) return;
    if (!self.operationSubmit) operation();
}

- (void)synchronizeResource:(id<MTLResource>)resource {
    // Shared resources are coherent through the CPU mapping used by this
    // prototype. Managed/private resource synchronization is not implemented.
    if (resource && [resource respondsToSelector:@selector(storageMode)] &&
        ((id<MTLResource>)resource).storageMode != MTLStorageModeShared &&
        self.commandFailure) self.commandFailure();
}

- (void)generateMipmapsForTexture:(id<MTLTexture>)texture {
    if (texture && texture.mipmapLevelCount > 1U && self.commandFailure) self.commandFailure();
}

- (void)optimizeContentsForGPUAccess:(id<MTLResource>)resource {
    if (resource && [resource respondsToSelector:@selector(storageMode)] &&
        ((id<MTLResource>)resource).storageMode != MTLStorageModeShared &&
        self.commandFailure) self.commandFailure();
}

- (void)optimizeContentsForCPUAccess:(id<MTLResource>)resource {
    if (resource && [resource respondsToSelector:@selector(storageMode)] &&
        ((id<MTLResource>)resource).storageMode != MTLStorageModeShared &&
        self.commandFailure) self.commandFailure();
}

- (void)copyFromBuffer:(id<MTLBuffer>)sourceBuffer
          sourceOffset:(NSUInteger)sourceOffset
             toTexture:(id<MTLTexture>)destinationTexture
      destinationSlice:(NSUInteger)destinationSlice
      destinationLevel:(NSUInteger)destinationLevel
     destinationOrigin:(MTLOrigin)destinationOrigin
       destinationSize:(MTLSize)destinationSize {
    (void)sourceBuffer; (void)sourceOffset; (void)destinationTexture;
    (void)destinationSlice; (void)destinationLevel; (void)destinationOrigin;
    (void)destinationSize;
    if (self.commandFailure) self.commandFailure();
}

- (void)copyFromTexture:(id<MTLTexture>)sourceTexture
            sourceSlice:(NSUInteger)sourceSlice
            sourceLevel:(NSUInteger)sourceLevel
           sourceOrigin:(MTLOrigin)sourceOrigin
             sourceSize:(MTLSize)sourceSize
                toBuffer:(id<MTLBuffer>)destinationBuffer
       destinationOffset:(NSUInteger)destinationOffset
  destinationBytesPerRow:(NSUInteger)destinationBytesPerRow
destinationBytesPerImage:(NSUInteger)destinationBytesPerImage {
    (void)sourceTexture; (void)sourceSlice; (void)sourceLevel; (void)sourceOrigin;
    (void)sourceSize; (void)destinationBuffer; (void)destinationOffset;
    (void)destinationBytesPerRow; (void)destinationBytesPerImage;
    if (self.commandFailure) self.commandFailure();
}

- (void)copyFromBuffer:(id<MTLBuffer>)sourceBuffer
          sourceOffset:(NSUInteger)sourceOffset
     sourceBytesPerRow:(NSUInteger)sourceBytesPerRow
   sourceBytesPerImage:(NSUInteger)sourceBytesPerImage
            sourceSize:(MTLSize)sourceSize
             toTexture:(id<MTLTexture>)destinationTexture
      destinationSlice:(NSUInteger)destinationSlice
      destinationLevel:(NSUInteger)destinationLevel
     destinationOrigin:(MTLOrigin)destinationOrigin {
    if (!sourceBuffer || !sourceBuffer.contents || !destinationTexture ||
        sourceOffset >= sourceBuffer.length || sourceSize.width == 0U || sourceSize.height == 0U) {
        return;
    }
    const uint8_t *srcPtr = (const uint8_t *)sourceBuffer.contents + sourceOffset;
    MTLRegion region = MTLRegionMake3D(destinationOrigin.x, destinationOrigin.y, destinationOrigin.z,
                                       sourceSize.width, sourceSize.height, sourceSize.depth > 0U ? sourceSize.depth : 1U);
    dispatch_block_t operation = ^{
        [destinationTexture replaceRegion:region
                              mipmapLevel:destinationLevel
                                    slice:destinationSlice
                                withBytes:srcPtr
                              bytesPerRow:sourceBytesPerRow
                            bytesPerImage:(sourceBytesPerImage > 0U ? sourceBytesPerImage : sourceBytesPerRow * sourceSize.height)];
    };
    if (self.operationSubmit && !self.operationSubmit(operation)) return;
    if (!self.operationSubmit) operation();
}

- (void)copyFromBuffer:(id<MTLBuffer>)sourceBuffer
          sourceOffset:(NSUInteger)sourceOffset
     sourceBytesPerRow:(NSUInteger)sourceBytesPerRow
   sourceBytesPerImage:(NSUInteger)sourceBytesPerImage
            sourceSize:(MTLSize)sourceSize
             toTexture:(id<MTLTexture>)destinationTexture
      destinationSlice:(NSUInteger)destinationSlice
      destinationLevel:(NSUInteger)destinationLevel
     destinationOrigin:(MTLOrigin)destinationOrigin
               options:(MTLBlitOption)options {
    (void)options;
    [self copyFromBuffer:sourceBuffer
            sourceOffset:sourceOffset
       sourceBytesPerRow:sourceBytesPerRow
     sourceBytesPerImage:sourceBytesPerImage
              sourceSize:sourceSize
               toTexture:destinationTexture
        destinationSlice:destinationSlice
        destinationLevel:destinationLevel
       destinationOrigin:destinationOrigin];
}

- (void)copyFromTexture:(id<MTLTexture>)sourceTexture
            sourceSlice:(NSUInteger)sourceSlice
            sourceLevel:(NSUInteger)sourceLevel
           sourceOrigin:(MTLOrigin)sourceOrigin
             sourceSize:(MTLSize)sourceSize
               toBuffer:(id<MTLBuffer>)destinationBuffer
      destinationOffset:(NSUInteger)destinationOffset
 destinationBytesPerRow:(NSUInteger)destinationBytesPerRow
destinationBytesPerImage:(NSUInteger)destinationBytesPerImage
                options:(MTLBlitOption)options {
    (void)options;
    [self copyFromTexture:sourceTexture
              sourceSlice:sourceSlice
              sourceLevel:sourceLevel
             sourceOrigin:sourceOrigin
               sourceSize:sourceSize
                 toBuffer:destinationBuffer
        destinationOffset:destinationOffset
   destinationBytesPerRow:destinationBytesPerRow
 destinationBytesPerImage:destinationBytesPerImage];
}

- (void)synchronizeTexture:(id<MTLTexture>)texture slice:(NSUInteger)slice level:(NSUInteger)level {
    (void)texture; (void)slice; (void)level;
}
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)texture slice:(NSUInteger)slice level:(NSUInteger)level {
    (void)texture; (void)slice; (void)level;
}
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)texture slice:(NSUInteger)slice level:(NSUInteger)level {
    (void)texture; (void)slice; (void)level;
}
- (void)updateFence:(id<MTLFence>)fence { (void)fence; }
- (void)waitForFence:(id<MTLFence>)fence { (void)fence; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup {}
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (uint64_t)globalTraceObjectID { return (uint64_t)(uintptr_t)self; }
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLBlitCommandEncoder: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}

- (void)endEncoding {
    if (_didEndEncoding) return;
    _didEndEncoding = YES;
    _batch.emitBatchEnd();
    if (self.encoderEnded) self.encoderEnded();
}

@end

@interface IntelXeMTLDevice : MTLIOAccelDevice <MTLDevice, IntelXePpgttDeviceBridge> {
    io_connect_t _xeUserClient;
    uint64_t _hwSubmittedBatches;
    uint64_t _rcsStateHeapVa;
    uint32_t _rcsStateHeapSize;
    uint64_t _arenaBaseVa;
    uint64_t _frontFbVa;
    uint64_t _backFbVa;
    BOOL _rcsStateUploaded;
}
- (BOOL)submitHardwareBlitRects:(const XeBlitRectWire *)rects count:(uint32_t)count;
- (BOOL)submitHardwareBcsBatch:(const uint32_t *)dwords count:(uint32_t)count;
- (BOOL)submitHardwareRcsBatch:(const uint32_t *)dwords count:(uint32_t)count;
- (BOOL)submitHardwareRcsTransaction:(const XePendingTransaction &)tx
                           outResult:(IntelXe::XeTransactionResultWire *)outResult;
- (BOOL)uploadRcsStateAtOffset:(uint32_t)offset data:(const void *)data size:(uint32_t)size;
- (void)ensureRcs3DStateHeapInitialized;
- (uint64_t)rcsStateHeapPpgttVa;
- (uint32_t)rcsStateHeapSize;
- (uint64_t)arenaBasePpgttVa;
- (BOOL)rcsStateHeapUploaded;
- (uint64_t)hardwareCompletedSubmits;
- (uint64_t)hardwareCompletedRcsSubmits;
@end

// ============================================================================
// IntelXeMTLCommandBuffer
// ============================================================================

@interface IntelXeMTLCommandBuffer : NSObject <MTLCommandBuffer> {
    MTLCommandBufferStatus _status;
    __strong id<MTLCommandQueue> _queue;
    __strong id<MTLDevice> _device;
    __strong NSMutableArray<MTLCommandBufferHandler> *_scheduledHandlers;
    __strong NSMutableArray<MTLCommandBufferHandler> *_completedHandlers;
    __strong NSMutableArray<id<MTLResource>> *_retainedResources;
    __strong NSMutableArray<dispatch_block_t> *_postSubmitOperations;
    __strong NSMutableDictionary *_userDictionary;
    __strong NSError *_error;
    __strong id<MTLDrawable> _pendingDrawable;
    std::vector<XeBlitRectWire> _pendingHwBlits;
    std::vector<std::vector<uint32_t>> _pendingBcsBatches;
    std::vector<uint32_t> _pendingRcsBatch;
    std::vector<XePendingTransaction> _pendingTransactions;
    CFTimeInterval _gpuStartTime;
    CFTimeInterval _gpuEndTime;
    BOOL _commandEncodingFailed;
    BOOL _hasCpuFallback;
    BOOL _hasGpuRenderDraw;
    BOOL _hasCpuBlitOperation;
    NSUInteger _renderEncoderCount;
    NSUInteger _openEncoderCount;
}
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithQueue:(id<MTLCommandQueue>)queue device:(id<MTLDevice>)device;
- (void)appendHardwareBlitRect:(XeBlitRectWire)rect;
- (void)appendBcsBatchDwords:(const uint32_t *)dwords count:(size_t)count;
- (void)appendRcsBatchDwords:(const uint32_t *)dwords count:(size_t)count;
- (void)appendRcsTransaction:(const XePendingTransaction &)tx;
- (void)appendPostSubmitOperation:(dispatch_block_t)operation;
- (void)markGpuRenderDraw;
- (BOOL)registerEncoder;
- (void)endEncoder;
- (BOOL)registerRenderEncoder;
- (BOOL)appendCpuBlitOperation:(dispatch_block_t)operation;
@end

@implementation IntelXeMTLCommandBuffer

- (instancetype)initWithQueue:(id<MTLCommandQueue>)queue device:(id<MTLDevice>)device {
    self = [super init];
    if (self) {
        _queue = queue;
        _device = device;
        _status = MTLCommandBufferStatusNotEnqueued;
        _scheduledHandlers = [NSMutableArray new];
        _completedHandlers = [NSMutableArray new];
        _retainedResources = [NSMutableArray new];
        _postSubmitOperations = [NSMutableArray new];
        _userDictionary = [NSMutableDictionary new];
    }
    return self;
}

- (id<MTLDevice>)device { return _device; }
- (id<MTLCommandQueue>)commandQueue { return _queue; }
- (BOOL)retainedReferences { return YES; }
- (MTLCommandBufferStatus)status { return _status; }
- (NSError *)error { return _error; }

- (void)enqueue {
    if (_status == MTLCommandBufferStatusNotEnqueued) {
        _status = MTLCommandBufferStatusEnqueued;
    }
}

- (void)addScheduledHandler:(MTLCommandBufferHandler)block {
    if (!block) return;
    @synchronized (self) {
        if (_status >= MTLCommandBufferStatusScheduled) {
            block(self);
            return;
        }
        [_scheduledHandlers addObject:[block copy]];
    }
}

- (void)addCompletedHandler:(MTLCommandBufferHandler)block {
    if (!block) return;
    @synchronized (self) {
        if (_status == MTLCommandBufferStatusCompleted || _status == MTLCommandBufferStatusError) {
            block(self);
            return;
        }
        [_completedHandlers addObject:[block copy]];
    }
}

- (void)presentDrawable:(id<MTLDrawable>)drawable {
    if (!drawable) return;
    @synchronized (self) {
        if (_status == MTLCommandBufferStatusCommitted ||
            _status == MTLCommandBufferStatusScheduled ||
            _status == MTLCommandBufferStatusCompleted ||
            _status == MTLCommandBufferStatusError || _pendingDrawable) {
            return;
        }
        _pendingDrawable = drawable;
    }
}

- (void)presentDrawable:(id<MTLDrawable>)drawable atTime:(CFTimeInterval)presentationTime {
    (void)presentationTime;
    [self presentDrawable:drawable];
}

- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(CFTimeInterval)duration {
    (void)duration;
    [self presentDrawable:drawable];
}

- (void)appendHardwareBlitRect:(XeBlitRectWire)rect {
    if (_status == MTLCommandBufferStatusCommitted ||
        _status == MTLCommandBufferStatusScheduled ||
        _status == MTLCommandBufferStatusCompleted ||
        _status == MTLCommandBufferStatusError) {
        _commandEncodingFailed = YES;
        return;
    }
    if (_pendingHwBlits.size() < 64U) {
        _pendingHwBlits.push_back(rect);
    } else {
        _commandEncodingFailed = YES;
    }
}

- (void)appendRcsBatchDwords:(const uint32_t *)dwords count:(size_t)count {
    if (_status == MTLCommandBufferStatusCommitted ||
        _status == MTLCommandBufferStatusScheduled ||
        _status == MTLCommandBufferStatusCompleted ||
        _status == MTLCommandBufferStatusError ||
        !dwords || count == 0U || _pendingRcsBatch.size() > 1024U ||
        count > (1024U - _pendingRcsBatch.size())) {
        _commandEncodingFailed = YES;
        return;
    }
    _pendingRcsBatch.insert(_pendingRcsBatch.end(), dwords, dwords + count);
}

- (void)appendPostSubmitOperation:(dispatch_block_t)operation {
    if (!operation) return;
    if (_status == MTLCommandBufferStatusCommitted ||
        _status == MTLCommandBufferStatusScheduled ||
        _status == MTLCommandBufferStatusCompleted ||
        _status == MTLCommandBufferStatusError) {
        _commandEncodingFailed = YES;
        return;
    }
    _hasCpuFallback = YES;
    if (_hasGpuRenderDraw || _hasCpuBlitOperation || _renderEncoderCount != 1U ||
        _postSubmitOperations.count >= 64U) {
        _commandEncodingFailed = YES;
        return;
    }
    [_postSubmitOperations addObject:[operation copy]];
}

- (void)markGpuRenderDraw {
    _hasGpuRenderDraw = YES;
    if (_hasCpuFallback || _hasCpuBlitOperation) _commandEncodingFailed = YES;
}

- (BOOL)appendCpuBlitOperation:(dispatch_block_t)operation {
    if (!operation || _status == MTLCommandBufferStatusCommitted ||
        _status == MTLCommandBufferStatusScheduled ||
        _status == MTLCommandBufferStatusCompleted ||
        _status == MTLCommandBufferStatusError) {
        _commandEncodingFailed = YES;
        return NO;
    }
    _hasCpuBlitOperation = YES;
    if (_hasGpuRenderDraw || _hasCpuFallback || _renderEncoderCount != 0U ||
        _postSubmitOperations.count >= 64U) {
        _commandEncodingFailed = YES;
        return NO;
    }
    [_postSubmitOperations addObject:[operation copy]];
    return YES;
}

- (BOOL)registerEncoder {
    if (_status == MTLCommandBufferStatusCommitted ||
        _status == MTLCommandBufferStatusScheduled ||
        _status == MTLCommandBufferStatusCompleted ||
        _status == MTLCommandBufferStatusError) {
        _commandEncodingFailed = YES;
        return NO;
    }
    ++_openEncoderCount;
    return YES;
}

- (void)endEncoder {
    if (_openEncoderCount > 0U) --_openEncoderCount;
}

- (BOOL)registerRenderEncoder {
    if (![self registerEncoder]) return NO;
    ++_renderEncoderCount;
    if (_hasCpuFallback) _commandEncodingFailed = YES;
    return YES;
}

- (void)commit {
    NSArray<MTLCommandBufferHandler> *schedCopy = nil;
    @synchronized (self) {
        if (_status == MTLCommandBufferStatusCommitted ||
            _status == MTLCommandBufferStatusScheduled ||
            _status == MTLCommandBufferStatusCompleted ||
            _status == MTLCommandBufferStatusError) {
            return;
        }
        _status = MTLCommandBufferStatusCommitted;
        _status = MTLCommandBufferStatusScheduled;
        schedCopy = [_scheduledHandlers copy];
        [_scheduledHandlers removeAllObjects];
    }
    for (MTLCommandBufferHandler h in schedCopy) {
        h(self);
    }

    BOOL submitOk = !_commandEncodingFailed;
    NSInteger errorCode = _commandEncodingFailed ? 1 : 0;
    NSString *errorText = _commandEncodingFailed
        ? @"Command buffer contains an unsupported or invalid command or resource operation."
        : nil;

    if (submitOk && ![_device isKindOfClass:[IntelXeMTLDevice class]]) {
        submitOk = NO;
        errorCode = 2;
        errorText = @"No IntelXe hardware device is attached to this command buffer.";
    }

    if (submitOk) {
        IntelXeMTLDevice *xeDev = (IntelXeMTLDevice *)_device;
        if (!_pendingHwBlits.empty() &&
            ![xeDev submitHardwareBlitRects:_pendingHwBlits.data()
                                      count:(uint32_t)_pendingHwBlits.size()]) {
            submitOk = NO;
            errorCode = 3;
            errorText = @"BCS0 command submission did not complete successfully.";
        }
        if (submitOk) {
            for (const auto &bcsBatch : _pendingBcsBatches) {
                if (!bcsBatch.empty() &&
                    ![xeDev submitHardwareBcsBatch:bcsBatch.data()
                                             count:(uint32_t)bcsBatch.size()]) {
                    submitOk = NO;
                    errorCode = 3;
                    errorText = @"BCS0 command batch submission did not complete successfully.";
                    break;
                }
            }
        }
        if (submitOk && !_pendingRcsBatch.empty() &&
            ![xeDev submitHardwareRcsBatch:_pendingRcsBatch.data()
                                     count:(uint32_t)_pendingRcsBatch.size()]) {
            submitOk = NO;
            errorCode = 4;
            errorText = @"RCS0 command submission did not complete successfully.";
        }
        if (submitOk) {
            for (const auto &tx : _pendingTransactions) {
                IntelXe::XeTransactionResultWire txRes {};
                if (![xeDev submitHardwareRcsTransaction:tx outResult:&txRes]) {
                    submitOk = NO;
                    errorCode = 4;
                    errorText = @"RCS0/GPGPU Arena transaction submission failed.";
                    break;
                }
                if (txRes.gpuStartNs != 0ULL) {
                    const CFTimeInterval s = static_cast<double>(txRes.gpuStartNs) * 1e-9;
                    const CFTimeInterval e = static_cast<double>(txRes.gpuEndNs) * 1e-9;
                    if (_gpuStartTime == 0.0 || s < _gpuStartTime) _gpuStartTime = s;
                    if (e > _gpuEndTime) _gpuEndTime = e;
                }
            }
        }
    }

    if (submitOk) {
        for (dispatch_block_t operation in _postSubmitOperations) {
            operation();
            if (_commandEncodingFailed) break;
        }
        if (_commandEncodingFailed) {
            submitOk = NO;
            errorCode = 5;
            errorText = @"A deferred CPU texture operation could not complete.";
        }
    }
    if (submitOk) {
        if (_pendingDrawable) [_pendingDrawable present];
        _status = MTLCommandBufferStatusCompleted;
    } else {
        _error = [NSError errorWithDomain:@"IntelXeMTLCommandBuffer"
                                     code:errorCode
                                 userInfo:@{NSLocalizedDescriptionKey: errorText ?: @"GPU command submission failed."}];
        _status = MTLCommandBufferStatusError;
    }

    NSArray<MTLCommandBufferHandler> *compCopy = nil;
    @synchronized (self) {
        compCopy = [_completedHandlers copy];
        [_completedHandlers removeAllObjects];
    }
    for (MTLCommandBufferHandler h in compCopy) {
        h(self);
    }
    // RCS submission is synchronous through the kernel fence, so resources may
    // be released only after the hardware submit attempt has returned.
    [_retainedResources removeAllObjects];
    _pendingHwBlits.clear();
    _pendingBcsBatches.clear();
    _pendingRcsBatch.clear();
    _pendingTransactions.clear();
    _pendingDrawable = nil;
    [_postSubmitOperations removeAllObjects];
}

- (void)appendBcsBatchDwords:(const uint32_t *)dwords count:(size_t)count {
    if (!dwords || count == 0U) return;
    _pendingBcsBatches.emplace_back(dwords, dwords + count);
}

- (void)appendRcsTransaction:(const XePendingTransaction &)tx {
    _pendingTransactions.push_back(tx);
}

- (void)waitUntilScheduled {}
- (void)waitUntilCompleted {}
- (CFTimeInterval)kernelStartTime { return _gpuStartTime; }
- (CFTimeInterval)kernelEndTime { return _gpuEndTime; }
- (CFTimeInterval)GPUStartTime { return _gpuStartTime; }
- (CFTimeInterval)GPUEndTime { return _gpuEndTime; }
- (id<MTLLogContainer>)logs { return nil; }
- (MTLCommandBufferErrorOption)errorOptions { return MTLCommandBufferErrorOptionNone; }
- (NSUInteger)protectionOptions { return 0U; }
- (void)setProtectionOptions:(NSUInteger)options { (void)options; }
- (id)deadlineProfile { return nil; }
- (void)setDeadlineProfile:(id)profile { (void)profile; }
- (NSMutableDictionary *)userDictionary {
    @synchronized (self) {
        if (!_userDictionary) _userDictionary = [NSMutableDictionary new];
        return _userDictionary;
    }
}
- (uint64_t)globalTraceObjectID { return (uint64_t)(uintptr_t)self; }
- (NSUInteger)listIndex { return 0U; }
- (void)setListIndex:(NSUInteger)idx { (void)idx; }
- (BOOL)isProfilingEnabled { return NO; }
- (void)setProfilingEnabled:(BOOL)enabled { (void)enabled; }
- (NSDictionary *)profilingResults { return @{}; }
- (int)responsibleProcess { return 0; }
- (void)setResponsibleProcess:(int)pid { (void)pid; }
- (BOOL)commitAndWaitUntilSubmitted { [self commit]; return YES; }
- (void)commitAndHold { [self commit]; }
- (void)commitWithDeadline:(uint64_t)deadline { (void)deadline; [self commit]; }
- (void)presentDrawable:(id<MTLDrawable>)drawable options:(NSDictionary *)options {
    (void)options;
    [self presentDrawable:drawable];
}
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup {}
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value {
    if ([event isKindOfClass:[IntelXeMTLSharedEvent class]]) {
        IntelXeMTLSharedEvent *se = (IntelXeMTLSharedEvent *)event;
        [self appendPostSubmitOperation:^{
            se.signaledValue = value;
        }];
    } else if ([event isKindOfClass:[IntelXeMTLEvent class]]) {
        IntelXeMTLEvent *ev = (IntelXeMTLEvent *)event;
        [self appendPostSubmitOperation:^{
            ev.signaledValue = value;
        }];
    }
}
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value {
    (void)event; (void)value;
}
- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLCommandBuffer: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}

- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)descriptor {
    const BOOL registered = [self registerRenderEncoder];
    __weak IntelXeMTLCommandBuffer *weakSelf = self;
    IntelXeMTLRenderCommandEncoder *enc =
        [[IntelXeMTLRenderCommandEncoder alloc] initWithDevice:_device
                                                   descriptor:(registered ? descriptor : nil)
                                                  batchSubmit:^(const uint32_t *dwords, size_t count) {
            [weakSelf appendRcsBatchDwords:dwords count:count];
        }
                                                resourceRetain:^(id<MTLResource> resource) {
            IntelXeMTLCommandBuffer *strongSelf = weakSelf;
            if (resource && strongSelf) {
                [strongSelf->_retainedResources addObject:resource];
            }
        }
                                                    postSubmit:^(dispatch_block_t operation) {
            [weakSelf appendPostSubmitOperation:operation];
        }
                                                 gpuDrawRecorded:^{
            [weakSelf markGpuRenderDraw];
        }
                                                commandFailure:^{
            IntelXeMTLCommandBuffer *strongSelf = weakSelf;
            if (strongSelf) strongSelf->_commandEncodingFailed = YES;
        }
                                                   encoderEnded:^{
            if (registered) [weakSelf endEncoder];
        }];
    if (!registered) return enc;

    // Render-pass clears are handled against the selected texture by the render
    // encoder. Do not enqueue a hard-coded 16x16 BCS blit here: it would modify
    // an unrelated corner of the display and does not implement Metal clear
    // semantics for the actual attachment.
    // Queue real Gen12 3D pipeline state + 3DPRIMITIVE batch for live RCS0 execution
    IntelXe::Gen12::Gen12BatchBuilder rcsBatch;
    rcsBatch.emitPipelineSelect3D();
    if ([_device isKindOfClass:[IntelXeMTLDevice class]]) {
        IntelXeMTLDevice *xeDev = (IntelXeMTLDevice *)_device;
        [xeDev ensureRcs3DStateHeapInitialized];
        const uint64_t heapVa = [xeDev rcsStateHeapPpgttVa];
        if (heapVa != 0ULL && [xeDev rcsStateHeapUploaded]) {
            // Stage N.1: If the color target is a real IOSurface or MTLTexture mapped in 48-bit PPGTT,
            // point RT0 RENDER_SURFACE_STATE directly to its live GPU VA!
            id<MTLTexture> colorTex = descriptor ? descriptor.colorAttachments[0].texture : nil;
            BOOL targetReady = NO;
            if ([colorTex isKindOfClass:[IntelXeMTLTexture class]]) {
                IntelXeMTLTexture *xeTex = (IntelXeMTLTexture *)colorTex;
                const uint64_t texGpuVa = [xeTex mapIntoPpgttIfNeeded];
                const NSUInteger rowPitch = [xeTex rowPitchBytes];
                const uint64_t minPitch = static_cast<uint64_t>(xeTex.width) * 4ULL;
                if (texGpuVa != 0ULL && (texGpuVa & 0xFFFULL) == 0ULL &&
                    [xeTex isBGRA8RenderTarget] &&
                    xeTex.width > 0 && xeTex.height > 0 &&
                    rowPitch >= minPitch && rowPitch <= 0x40000U &&
                    (rowPitch & 63U) == 0U &&
                    xeTex.width <= 16384U && xeTex.height <= 16384U) {
                    IntelXe::Gen12::RenderSurfaceState rt0 =
                        IntelXe::Gen12::buildRenderSurfaceStateBGRA8(
                            texGpuVa, static_cast<uint32_t>(xeTex.width),
                            static_cast<uint32_t>(xeTex.height),
                            static_cast<uint32_t>(rowPitch));
                    targetReady = [xeDev uploadRcsStateAtOffset:
                        (IntelXe::Gen12::kHeapSurfaceStateOffset + IntelXe::Gen12::kRt0SurfaceStateOffset)
                        data:rt0.dw size:sizeof(rt0.dw)];
                }
            }
            if (!targetReady) {
                // Do not submit a draw with a stale/default RT0 surface state.
                // The current Gen12 path supports only mapped BGRA8 render targets.
                _commandEncodingFailed = YES;
            }
            uint32_t targetWidth = 1920U;
            uint32_t targetHeight = 1080U;
            if (descriptor && descriptor.colorAttachments[0].texture &&
                descriptor.colorAttachments[0].texture.width <= 16384U &&
                descriptor.colorAttachments[0].texture.height <= 16384U) {
                targetWidth = static_cast<uint32_t>(descriptor.colorAttachments[0].texture.width);
                targetHeight = static_cast<uint32_t>(descriptor.colorAttachments[0].texture.height);
            }
            const float viewportState[16] = {
                static_cast<float>(targetWidth) * 0.5f,
                -static_cast<float>(targetHeight) * 0.5f,
                1.0f,
                static_cast<float>(targetWidth) * 0.5f,
                static_cast<float>(targetHeight) * 0.5f,
                0.0f, 0.0f, 0.0f,
                -16384.0f, 16384.0f, -16384.0f, 16384.0f,
                0.0f,
                static_cast<float>(targetWidth > 0U ? targetWidth - 1U : 0U),
                0.0f,
                static_cast<float>(targetHeight > 0U ? targetHeight - 1U : 0U)
            };
            if (![xeDev uploadRcsStateAtOffset:
                    (IntelXe::Gen12::kHeapDynamicStateOffset + IntelXe::Gen12::kSfClipViewportOffset)
                    data:viewportState size:sizeof(viewportState)]) {
                _commandEncodingFailed = YES;
            }
            const float ccVp[2] = { 0.0f, 1.0f };
            const uint32_t scissor[2] = {
                0U,
                (((targetHeight > 0U ? targetHeight - 1U : 0U) & 0xFFFFU) << 16) |
                ((targetWidth > 0U ? targetWidth - 1U : 0U) & 0xFFFFU)
            };
            if (![xeDev uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapDynamicStateOffset + 0x00C0U)
                                           data:ccVp size:sizeof(ccVp)] ||
                ![xeDev uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapDynamicStateOffset + 0x0100U)
                                           data:scissor size:sizeof(scissor)]) {
                _commandEncodingFailed = YES;
            }
            rcsBatch.emitStateBaseAddress(heapVa + IntelXe::Gen12::kHeapGeneralStateOffset,
                                          heapVa + IntelXe::Gen12::kHeapSurfaceStateOffset,
                                          heapVa + IntelXe::Gen12::kHeapDynamicStateOffset,
                                          heapVa + IntelXe::Gen12::kHeapInstructionOffset);
            rcsBatch.emitUrbDefaultPartitioning();
            rcsBatch.emitStatePointers(IntelXe::Gen12::kSfClipViewportOffset,
                                       IntelXe::Gen12::kBlendStateOffset,
                                       IntelXe::Gen12::kBindingTableOffset);
            rcsBatch.emitNullDepthBuffer();
            rcsBatch.emitViewportAndRasterDefaults(1920U, 1080U);
            // Stage N.2: Program VF Vertex Buffer + Vertex Elements + VS/SBE/PS stages + 3DPRIMITIVE
            rcsBatch.emitVertexBuffers(heapVa + IntelXe::Gen12::kHeapGeneralStateOffset, 16U, 48U);
            rcsBatch.emitVertexElementsFloat4();
            // Shader-stage state is emitted by setRenderPipelineState().
            // Do not enqueue an unconditional diagnostic draw here; user draws
            // are appended by the render encoder when endEncoding() is called.
        } else {
            // Sandboxed clients (e.g. WindowServer) without direct IntelXeUserClient
            // still complete command buffers cleanly without triggering GPU recovery.
            return enc;
        }
    } else {
        return enc;
    }
    [self appendRcsBatchDwords:rcsBatch.data() count:rcsBatch.dwordCount()];
    return enc;
}

- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
    const BOOL registered = [self registerEncoder];
    __weak IntelXeMTLCommandBuffer *weakSelf = self;
    IntelXeMTLBlitCommandEncoder *enc =
        [[IntelXeMTLBlitCommandEncoder alloc] initWithDevice:_device];
    enc.encoderEnded = ^{
        if (registered) [weakSelf endEncoder];
    };
    enc.commandFailure = ^{
        IntelXeMTLCommandBuffer *strongSelf = weakSelf;
        if (strongSelf) strongSelf->_commandEncodingFailed = YES;
    };
    enc.operationSubmit = ^BOOL(dispatch_block_t operation) {
        return weakSelf ? [weakSelf appendCpuBlitOperation:operation] : NO;
    };
    return enc;
}

- (id<MTLBlitCommandEncoder>)blitCommandEncoderWithDescriptor:(MTLBlitPassDescriptor *)blitPassDescriptor {
    (void)blitPassDescriptor;
    return [self blitCommandEncoder];
}

- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
    const BOOL registered = [self registerEncoder];
    __weak IntelXeMTLCommandBuffer *weakSelf = self;
    IntelXeMTLComputeCommandEncoder *enc = [IntelXeMTLComputeCommandEncoder new];
    enc.device = _device;
    enc.transactionSubmit = ^(const XePendingTransaction &tx) {
        [weakSelf appendRcsTransaction:tx];
    };
    enc.resourceRetain = ^(id<MTLResource> resource) {
        IntelXeMTLCommandBuffer *strongSelf = weakSelf;
        if (resource && strongSelf) {
            [strongSelf->_retainedResources addObject:resource];
        }
    };
    enc.encoderEnded = ^{
        if (registered) [weakSelf endEncoder];
    };
    enc.commandFailure = ^{
        IntelXeMTLCommandBuffer *strongSelf = weakSelf;
        if (strongSelf) strongSelf->_commandEncodingFailed = YES;
    };
    return enc;
}

- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDispatchType:(MTLDispatchType)dispatchType {
    (void)dispatchType;
    return [self computeCommandEncoder];
}

- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDescriptor:(MTLComputePassDescriptor *)computePassDescriptor {
    (void)computePassDescriptor;
    return [self computeCommandEncoder];
}

@end

// ============================================================================
// IntelXeMTLCommandQueue
// ============================================================================

@interface IntelXeMTLCommandQueue : MTLIOAccelCommandQueue <MTLCommandQueue> {
    __weak id<MTLDevice> _xeDevice;
    NSUInteger _gpuPriority;
    NSUInteger _bgPriority;
}
- (instancetype)initWithXeDevice:(MTLIOAccelDevice *)device descriptor:(MTLCommandQueueDescriptor *)descriptor;
@end

@implementation IntelXeMTLCommandQueue

- (instancetype)initWithXeDevice:(MTLIOAccelDevice *)device descriptor:(MTLCommandQueueDescriptor *)descriptor {
    self = [super initWithDevice:device descriptor:descriptor];
    if (self) {
        _xeDevice = (id<MTLDevice>)device;
        _gpuPriority = 2;
        _bgPriority = 2;
    }
    return self;
}

- (BOOL)_setGPUPriority:(NSUInteger)priority backgroundPriority:(NSUInteger)bgPriority {
    _gpuPriority = priority;
    _bgPriority = bgPriority;
    return YES;
}

- (BOOL)setGPUPriority:(NSUInteger)priority {
    _gpuPriority = priority;
    return YES;
}

- (BOOL)setGPUPriority:(NSUInteger)priority offset:(unsigned short)offset {
    (void)offset;
    _gpuPriority = priority;
    return YES;
}

- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority {
    _bgPriority = priority;
    return YES;
}

- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority offset:(unsigned short)offset {
    (void)offset;
    _bgPriority = priority;
    return YES;
}

- (NSUInteger)getGPUPriority { return _gpuPriority; }
- (NSUInteger)getBackgroundGPUPriority { return _bgPriority; }

- (id<MTLCommandBuffer>)commandBuffer {
    return [[IntelXeMTLCommandBuffer alloc] initWithQueue:self device:_xeDevice];
}

- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences {
    // The bring-up command buffer retains all bound resources until its
    // synchronous submit completes; do not pretend to provide unretained mode.
    return [[IntelXeMTLCommandBuffer alloc] initWithQueue:self device:_xeDevice];
}

- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)descriptor {
    (void)descriptor;
    return [[IntelXeMTLCommandBuffer alloc] initWithQueue:self device:_xeDevice];
}

- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)descriptor
                                               error:(NSError * _Nullable __autoreleasing *)error {
    (void)descriptor;
    if (error) *error = nil;
    return [[IntelXeMTLCommandBuffer alloc] initWithQueue:self device:_xeDevice];
}

@end

// ============================================================================
// IntelXeMTLDevice (NSPrincipalClass for IntelXeMTLDriver.bundle)
// ============================================================================

static NSUncaughtExceptionHandler *gPrevExceptionHandler = nullptr;
static void intelXeUncaughtExceptionHandler(NSException *exception) {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] UNCAUGHT EXCEPTION: %{public}@ — %{public}@",
                 exception.name, exception.reason);
    NSArray<NSString *> *syms = exception.callStackSymbols;
    NSUInteger lim = syms.count < 16U ? syms.count : 16U;
    for (NSUInteger i = 0; i < lim; ++i) {
        os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL]   %{public}@", syms[i]);
    }
    if (gPrevExceptionHandler) gPrevExceptionHandler(exception);
}

@implementation IntelXeMTLDevice

+ (void)load {
    Protocol *spiProto = objc_getProtocol("MTLDeviceSPI");
    if (spiProto) {
        class_addProtocol(self, spiProto);
    }
    gPrevExceptionHandler = NSGetUncaughtExceptionHandler();
    NSSetUncaughtExceptionHandler(&intelXeUncaughtExceptionHandler);
}

- (instancetype)initWithAcceleratorPort:(io_service_t)acceleratorPort {
    self = [super initWithAcceleratorPort:acceleratorPort];
    if (self) {
        _xeUserClient = IO_OBJECT_NULL;
        _hwSubmittedBatches = 0;
        _rcsStateHeapVa = 0;
        _rcsStateHeapSize = 0;
        _arenaBaseVa = 0;
        _frontFbVa = 0;
        _backFbVa = 0;
        _rcsStateUploaded = NO;
        io_service_t pciSvc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXePCI"));
        if (pciSvc != IO_OBJECT_NULL) {
            kern_return_t kr = IOServiceOpen(pciSvc, mach_task_self(), 0, &_xeUserClient);
            IOObjectRelease(pciSvc);
            if (kr != KERN_SUCCESS) {
                _xeUserClient = IO_OBJECT_NULL;
            }
        }
        // Fallback: open the IntelXeUserClient bridge directly through IntelXeAccelerator::newUserClient
        if (_xeUserClient == IO_OBJECT_NULL && acceleratorPort != IO_OBJECT_NULL) {
            kern_return_t kr = IOServiceOpen(
                acceleratorPort, mach_task_self(),
                IntelXe::kIntelXeAccelBridgeUserClientType, &_xeUserClient);
            if (kr != KERN_SUCCESS) {
                _xeUserClient = IO_OBJECT_NULL;
            }
        }
        [self ensureRcs3DStateHeapInitialized];
        os_log(OS_LOG_DEFAULT, "[IntelXeMTL] IntelXeMTLDevice initialized (port=0x%x, regID=0x%llx, hwUC=0x%x, heapVa=0x%llx, arenaVa=0x%llx, uploaded=%d)",
               acceleratorPort, (unsigned long long)[self registryID], _xeUserClient,
               (unsigned long long)_rcsStateHeapVa, (unsigned long long)_arenaBaseVa, (int)_rcsStateUploaded);
    }
    return self;
}

- (void)dealloc {
    if (_xeUserClient != IO_OBJECT_NULL) {
        IOServiceClose(_xeUserClient);
        _xeUserClient = IO_OBJECT_NULL;
    }
}

- (BOOL)submitHardwareBlitRects:(const XeBlitRectWire *)rects count:(uint32_t)count {
    if (_xeUserClient == IO_OBJECT_NULL || !rects || count == 0) {
        return NO;
    }
    kern_return_t kr = IOConnectCallStructMethod(
        _xeUserClient, kXeSelectorSubmitBlitBatch,
        rects, count * sizeof(XeBlitRectWire),
        nullptr, nullptr);
    if (kr == KERN_SUCCESS) {
        _hwSubmittedBatches++;
        return YES;
    }
    return NO;
}

- (BOOL)submitHardwareBcsBatch:(const uint32_t *)dwords count:(uint32_t)count {
    if (_xeUserClient == IO_OBJECT_NULL || !dwords || count == 0) {
        return NO;
    }
    kern_return_t kr = IOConnectCallStructMethod(
        _xeUserClient, kXeSelectorSubmitBcsCommandBatch,
        dwords, count * sizeof(uint32_t),
        nullptr, nullptr);
    if (kr == KERN_SUCCESS) {
        _hwSubmittedBatches++;
        return YES;
    }
    return NO;
}

- (BOOL)submitHardwareRcsBatch:(const uint32_t *)dwords count:(uint32_t)count {
    if (_xeUserClient == IO_OBJECT_NULL || !dwords || count == 0) {
        return NO;
    }
    kern_return_t kr = IOConnectCallStructMethod(
        _xeUserClient, kXeSelectorSubmitRcsBatch,
        dwords, count * sizeof(uint32_t),
        nullptr, nullptr);
    if (kr == KERN_SUCCESS) {
        _hwSubmittedBatches++;
        return YES;
    }
    return NO;
}

- (BOOL)submitHardwareRcsTransaction:(const XePendingTransaction &)tx
                           outResult:(IntelXe::XeTransactionResultWire *)outResult {
    if (_xeUserClient == IO_OBJECT_NULL || tx.commands.empty()) {
        return NO;
    }
    IntelXe::XeRcsTransactionWire wire {};
    wire.surfaceStateUserPtr     = tx.surfaceState.empty() ? 0ULL : (uint64_t)(uintptr_t)tx.surfaceState.data();
    wire.surfaceStateSize        = (uint32_t)tx.surfaceState.size();
    wire.patchStateBaseAddresses = tx.patchSba ? 1U : 0U;
    wire.dynamicStateUserPtr     = tx.dynamicState.empty() ? 0ULL : (uint64_t)(uintptr_t)tx.dynamicState.data();
    wire.dynamicStateSize        = (uint32_t)tx.dynamicState.size();
    wire.instructionUserPtr      = tx.instructionData.empty() ? 0ULL : (uint64_t)(uintptr_t)tx.instructionData.data();
    wire.instructionSize         = (uint32_t)tx.instructionData.size();
    wire.generalStateUserPtr     = tx.generalState.empty() ? 0ULL : (uint64_t)(uintptr_t)tx.generalState.data();
    wire.generalStateSize        = (uint32_t)tx.generalState.size();
    wire.commandsUserPtr         = (uint64_t)(uintptr_t)tx.commands.data();
    wire.commandByteSize         = (uint32_t)(tx.commands.size() * sizeof(uint32_t));
    wire.flags                   = tx.isGpgpu ? 1U : 0U;

    IntelXe::XeTransactionResultWire res {};
    size_t outSize = sizeof(res);
    kern_return_t kr = IOConnectCallStructMethod(
        _xeUserClient, kXeSelectorSubmitRcsCommandTransaction,
        &wire, sizeof(wire),
        &res, &outSize);
    if (outResult) {
        *outResult = res;
    }
    if (kr == KERN_SUCCESS && res.status == 0U) {
        _hwSubmittedBatches++;
        return YES;
    }
    return NO;
}

- (BOOL)uploadRcsStateAtOffset:(uint32_t)offset data:(const void *)data size:(uint32_t)size {
    if (_xeUserClient == IO_OBJECT_NULL || !data || size == 0 || size > 4096U) {
        return NO;
    }
    uint64_t scalarIn = offset;
    kern_return_t kr = IOConnectCallMethod(
        _xeUserClient, kXeSelectorUploadRcsState,
        &scalarIn, 1U,
        data, size,
        nullptr, nullptr,
        nullptr, nullptr);
    return (kr == KERN_SUCCESS);
}

- (void)ensureRcs3DStateHeapInitialized {
    if (_rcsStateUploaded || _xeUserClient == IO_OBJECT_NULL) {
        return;
    }
    uint64_t out[5] = {};
    uint32_t outCnt = 5;
    if (IOConnectCallScalarMethod(_xeUserClient, kXeSelectorGetRcsHeapInfo,
                                  nullptr, 0, out, &outCnt) != KERN_SUCCESS || outCnt < 4) {
        return;
    }
    _rcsStateHeapVa   = out[0];
    _rcsStateHeapSize = (uint32_t)out[1];
    _frontFbVa        = out[2];
    _backFbVa         = out[3];
    _arenaBaseVa      = (outCnt >= 5U) ? out[4] : 0ULL;
    if (_rcsStateHeapVa == 0ULL || _rcsStateHeapSize < 0x10000U || _frontFbVa == 0ULL) {
        return;
    }

    // 1) Binding Table (entry 0 -> RT0 RENDER_SURFACE_STATE at +0x0040)
    uint32_t bindingTable[8] = { IntelXe::Gen12::kRt0SurfaceStateOffset };
    BOOL ok = [self uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapSurfaceStateOffset + IntelXe::Gen12::kBindingTableOffset)
                                      data:bindingTable
                                      size:sizeof(bindingTable)];

    // 2) RT0 RENDER_SURFACE_STATE (1920x1080 BGRA8 pointing to 48-bit PPGTT Front FB)
    IntelXe::Gen12::RenderSurfaceState rt0 =
        IntelXe::Gen12::buildRenderSurfaceStateBGRA8(_frontFbVa, 1920U, 1080U, 1920U * 4U);
    ok = ok && [self uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapSurfaceStateOffset + IntelXe::Gen12::kRt0SurfaceStateOffset)
                                       data:rt0.dw
                                       size:sizeof(rt0.dw)];

    // 3) SF_CLIP_VIEWPORT (16 floats, 64 bytes: 1920x1080 Metal NDC -> screen)
    float viewport[16] = {
        960.0f, -540.0f, 1.0f, 960.0f,
        540.0f, 0.0f, 0.0f, 0.0f,
        -16384.0f, 16384.0f, -16384.0f, 16384.0f,
        0.0f, 1919.0f, 0.0f, 1079.0f
    };
    ok = ok && [self uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapDynamicStateOffset + IntelXe::Gen12::kSfClipViewportOffset)
                                       data:viewport
                                       size:sizeof(viewport)];

    // 4) BLEND_STATE (16 bytes: header + RT0 src-over alpha blend disabled by default)
    uint32_t blendState[4] = { 0U, 0U, 0U, 0U };
    ok = ok && [self uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapDynamicStateOffset + IntelXe::Gen12::kBlendStateOffset)
                                       data:blendState
                                       size:sizeof(blendState)];

    // 5) Gen12 EU ISA binaries into Instruction Heap (+0x8000)
    auto vsIsa = IntelXe::Gen12::assembleGen12PassThroughVs();
    auto psSolidIsa = IntelXe::Gen12::assembleGen12SolidColorPs();
    auto psCompIsa = IntelXe::Gen12::assembleGen12TexturedCompositePs();
    if (!vsIsa.empty()) {
        ok = ok && [self uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapInstructionOffset + IntelXe::Gen12::kVsKernelOffset)
                                           data:vsIsa.data()
                                           size:(uint32_t)(vsIsa.size() * sizeof(uint32_t))];
    }
    if (!psSolidIsa.empty()) {
        ok = ok && [self uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapInstructionOffset + IntelXe::Gen12::kPsSolidKernelOffset)
                                           data:psSolidIsa.data()
                                           size:(uint32_t)(psSolidIsa.size() * sizeof(uint32_t))];
    }
    if (!psCompIsa.empty()) {
        ok = ok && [self uploadRcsStateAtOffset:(IntelXe::Gen12::kHeapInstructionOffset + IntelXe::Gen12::kPsCompositeKernelOffset)
                                           data:psCompIsa.data()
                                           size:(uint32_t)(psCompIsa.size() * sizeof(uint32_t))];
    }

    // 6) Fullscreen triangle vertices (3x float4 NDC positions = 48 bytes) in General State Heap (+0xC000)
    const float triVerts[12] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         3.0f, -1.0f, 0.0f, 1.0f,
        -1.0f,  3.0f, 0.0f, 1.0f
    };
    ok = ok && [self uploadRcsStateAtOffset:IntelXe::Gen12::kHeapGeneralStateOffset
                                       data:triVerts
                                       size:sizeof(triVerts)];

    _rcsStateUploaded = ok;
}

- (BOOL)mapUserBuffer:(const void *)ptr size:(size_t)size outHandle:(uint64_t *)outHandle outGpuVa:(uint64_t *)outGpuVa {
    if (_xeUserClient == IO_OBJECT_NULL || !ptr || size == 0 || !outHandle || !outGpuVa) {
        return NO;
    }
    uint64_t inScalars[2] = { (uint64_t)(uintptr_t)ptr, (uint64_t)size };
    uint64_t outScalars[2] = {};
    uint32_t outCnt = 2;
    kern_return_t kr = IOConnectCallScalarMethod(
        _xeUserClient, kXeSelectorMapUserSurface,
        inScalars, 2U,
        outScalars, &outCnt);
    if (kr == KERN_SUCCESS && outCnt >= 2U && outScalars[0] != 0ULL && outScalars[1] != 0ULL) {
        *outHandle = outScalars[0];
        *outGpuVa  = outScalars[1];
        return YES;
    }
    return NO;
}

- (void)unmapUserBufferHandle:(uint64_t)handle {
    if (_xeUserClient == IO_OBJECT_NULL || handle == 0ULL) {
        return;
    }
    uint64_t inScalar = handle;
    (void)IOConnectCallScalarMethod(
        _xeUserClient, kXeSelectorUnmapUserSurface,
        &inScalar, 1U,
        nullptr, nullptr);
}

- (uint64_t)rcsStateHeapPpgttVa { return _rcsStateHeapVa; }
- (uint32_t)rcsStateHeapSize { return _rcsStateHeapSize; }
- (uint64_t)arenaBasePpgttVa { return _arenaBaseVa; }
- (BOOL)rcsStateHeapUploaded { return _rcsStateUploaded; }

- (uint64_t)hardwareCompletedSubmits {
    if (_xeUserClient == IO_OBJECT_NULL) {
        return 0;
    }
    uint64_t out[6] = {};
    uint32_t outCnt = 6;
    if (IOConnectCallScalarMethod(_xeUserClient, kXeSelectorGetInfo, nullptr, 0, out, &outCnt) == KERN_SUCCESS) {
        return out[4];
    }
    return 0;
}

- (uint64_t)hardwareCompletedRcsSubmits {
    if (_xeUserClient == IO_OBJECT_NULL) {
        return 0;
    }
    uint64_t out[6] = {};
    uint32_t outCnt = 6;
    if (IOConnectCallScalarMethod(_xeUserClient, kXeSelectorGetInfo, nullptr, 0, out, &outCnt) == KERN_SUCCESS && outCnt >= 6) {
        return out[5];
    }
    return 0;
}

- (NSString *)name {
    return @"Intel(R) Iris(R) Xe Graphics (Tiger Lake-LP GT2)";
}

- (NSString *)vendorName {
    return @"Intel";
}

- (NSString *)productName {
    return @"Intel(R) Iris(R) Xe Graphics";
}

- (NSString *)familyName {
    return @"IntelXeGen12LP";
}

- (NSUInteger)featureProfile {
    return 10002; // macOS GPUFamily2 v1
}

- (void)doesNotRecognizeSelector:(SEL)aSelector {
    os_log_error(OS_LOG_DEFAULT, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLDevice: %{public}s", sel_getName(aSelector));
    [super doesNotRecognizeSelector:aSelector];
}

- (BOOL)isLowPower { return YES; }
- (BOOL)isHeadless { return NO; }
- (BOOL)isRemovable { return NO; }
- (BOOL)hasUnifiedMemory { return YES; }
- (BOOL)isDepth24Stencil8PixelFormatSupported { return NO; }
- (MTLReadWriteTextureTier)readWriteTextureSupport { return MTLReadWriteTextureTierNone; }
- (MTLArgumentBuffersTier)argumentBuffersSupport { return MTLArgumentBuffersTier1; }
- (BOOL)areRasterOrderGroupsSupported { return NO; }
- (BOOL)supports32BitFloatFiltering { return YES; }
- (BOOL)supports32BitMSAA { return NO; }
- (BOOL)supportsQueryTextureLOD { return NO; }
- (BOOL)supportsBCTextureCompression { return NO; }
- (BOOL)supportsPullModelInterpolation { return NO; }
- (BOOL)areBarycentricCoordsSupported { return NO; }
- (BOOL)supportsShaderBarycentricCoordinates { return NO; }
- (BOOL)supportsDynamicLibraries { return NO; }
- (BOOL)supportsRenderDynamicLibraries { return NO; }
- (BOOL)supportsRaytracing { return NO; }
- (BOOL)supportsRaytracingFromRender { return NO; }
- (BOOL)supportsFunctionPointers { return NO; }
- (BOOL)supportsFunctionPointersFromRender { return NO; }
- (BOOL)supportsPrimitiveMotionBlur { return NO; }
- (BOOL)supportsCounterSampling:(MTLCounterSamplingPoint)samplingPoint { (void)samplingPoint; return NO; }
- (NSUInteger)currentAllocatedSize { return 0U; }
- (uint64_t)maxTransferRate { return 0ULL; }
- (uint64_t)peerGroupID { return 0ULL; }
- (uint32_t)peerIndex { return 0U; }
- (uint32_t)peerCount { return 0U; }
- (MTLDeviceLocation)location { return MTLDeviceLocationBuiltIn; }
- (NSUInteger)locationNumber { return 0U; }
- (NSUInteger)maxArgumentBufferSamplerCount { return 16U; }
- (BOOL)areProgrammableSamplePositionsSupported { return NO; }
- (uint64_t)recommendedMaxWorkingSetSize { return 1536ULL * 1024ULL * 1024ULL; }
- (NSUInteger)maxBufferLength { return 128ULL * 1024ULL * 1024ULL; }
- (MTLSize)maxThreadsPerThreadgroup { return MTLSizeMake(256U, 256U, 64U); }
- (NSUInteger)maxThreadgroupMemoryLength { return 32768U; }
- (id<MTLEvent>)newEvent {
    IntelXeMTLEvent *ev = [IntelXeMTLEvent new];
    ev.device = self;
    return ev;
}
- (id<MTLSharedEvent>)newSharedEvent {
    IntelXeMTLSharedEvent *se = [IntelXeMTLSharedEvent new];
    se.device = self;
    return se;
}
- (id<MTLSharedEvent>)newSharedEventWithHandle:(MTLSharedEventHandle *)sharedEventHandle {
    (void)sharedEventHandle;
    return [self newSharedEvent];
}
- (id<MTLFence>)newFence {
    IntelXeMTLFence *f = [IntelXeMTLFence new];
    f.device = self;
    return f;
}

- (BOOL)supportsFamily:(MTLGPUFamily)gpuFamily {
    return gpuFamily == MTLGPUFamilyMac2;
}

- (BOOL)supportsFeatureSet:(MTLFeatureSet)featureSet {
    return featureSet == MTLFeatureSet_macOS_GPUFamily2_v1;
}

- (BOOL)supportsTextureSampleCount:(NSUInteger)sampleCount {
    return sampleCount == 1U;
}

- (id<MTLCommandQueue>)newCommandQueue {
    MTLCommandQueueDescriptor *desc = [MTLCommandQueueDescriptor new];
    return [self newCommandQueueWithDescriptor:desc];
}

- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)maxCommandBufferCount {
    MTLCommandQueueDescriptor *desc = [MTLCommandQueueDescriptor new];
    desc.maxCommandBufferCount = maxCommandBufferCount;
    return [self newCommandQueueWithDescriptor:desc];
}

- (id<MTLCommandQueue>)newCommandQueueWithDescriptor:(MTLCommandQueueDescriptor *)descriptor {
    return [[IntelXeMTLCommandQueue alloc] initWithXeDevice:self descriptor:descriptor];
}

- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return [[IntelXeMTLBuffer alloc] initWithDevice:self length:length options:options];
}

- (id<MTLBuffer>)newBufferWithBytes:(const void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options {
    return [[IntelXeMTLBuffer alloc] initWithDevice:self bytes:pointer length:length options:options];
}

- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *, NSUInteger))deallocator {
    return [[IntelXeMTLBuffer alloc] initWithDevice:self bytesNoCopy:pointer length:length options:options deallocator:deallocator];
}

- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    return [[IntelXeMTLTexture alloc] initWithDevice:self descriptor:descriptor iosurface:nullptr plane:0];
}

- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor iosurface:(IOSurfaceRef)iosurface plane:(NSUInteger)plane {
    return [[IntelXeMTLTexture alloc] initWithDevice:self descriptor:descriptor iosurface:iosurface plane:plane];
}

- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor iosurface:(IOSurfaceRef)iosurface plane:(NSUInteger)plane slice:(NSUInteger)slice {
    if (slice != 0U) return nil;
    return [[IntelXeMTLTexture alloc] initWithDevice:self descriptor:descriptor iosurface:iosurface plane:plane];
}

- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)descriptor {
    (void)descriptor;
    return {0U, 1U};
}

- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    (void)length;
    (void)options;
    return {0U, 1U};
}

- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)descriptor {
    (void)descriptor;
    return nil;
}

- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)descriptor {
    if (!descriptor) return nil;
    IntelXeMTLSamplerState *s = [IntelXeMTLSamplerState new];
    s.device = self;
    s.label = descriptor.label;
    s.minFilter = descriptor.minFilter;
    s.magFilter = descriptor.magFilter;
    s.sAddressMode = descriptor.sAddressMode;
    s.tAddressMode = descriptor.tAddressMode;
    const auto supportedAddressMode = [](MTLSamplerAddressMode mode) {
        return mode == MTLSamplerAddressModeClampToEdge ||
               mode == MTLSamplerAddressModeClampToZero ||
               mode == MTLSamplerAddressModeRepeat ||
               mode == MTLSamplerAddressModeMirrorRepeat ||
               mode == MTLSamplerAddressModeMirrorClampToEdge;
    };
    s.supported =
        (descriptor.minFilter == MTLSamplerMinMagFilterNearest ||
         descriptor.minFilter == MTLSamplerMinMagFilterLinear) &&
        (descriptor.magFilter == MTLSamplerMinMagFilterNearest ||
         descriptor.magFilter == MTLSamplerMinMagFilterLinear) &&
        descriptor.mipFilter == MTLSamplerMipFilterNotMipmapped &&
        descriptor.normalizedCoordinates &&
        descriptor.compareFunction == MTLCompareFunctionNever &&
        descriptor.maxAnisotropy == 1U &&
        supportedAddressMode(descriptor.sAddressMode) &&
        supportedAddressMode(descriptor.tAddressMode);
    return s;
}

- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)descriptor {
    if (!descriptor) return nil;
    IntelXeMTLDepthStencilState *ds = [IntelXeMTLDepthStencilState new];
    ds.device = self;
    ds.label = descriptor.label;
    ds.depthCompareFunction = descriptor.depthCompareFunction;
    ds.depthWriteEnabled = descriptor.depthWriteEnabled;
    return ds;
}

- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                             error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    if (!descriptor || !descriptor.vertexFunction) {
        if (error) *error = [NSError errorWithDomain:@"IntelXeMTLRenderPipeline" code:1
            userInfo:@{NSLocalizedDescriptionKey: @"IntelXe requires a vertex function."}];
        return nil;
    }
    if (![descriptor.vertexFunction isKindOfClass:[IntelXeMTLFunction class]] ||
        (descriptor.fragmentFunction && ![descriptor.fragmentFunction isKindOfClass:[IntelXeMTLFunction class]])) {
        if (error) *error = [NSError errorWithDomain:@"IntelXeMTLRenderPipeline" code:7
            userInfo:@{NSLocalizedDescriptionKey: @"Invalid Metal function object."}];
        return nil;
    }
    if (descriptor.rasterSampleCount > 8U) {
        if (error) *error = [NSError errorWithDomain:@"IntelXeMTLRenderPipeline" code:3
            userInfo:@{NSLocalizedDescriptionKey: @"Unsupported sample count."}];
        return nil;
    }

    IntelXeMTLFunction *vsFn = (IntelXeMTLFunction *)descriptor.vertexFunction;
    IntelXeMTLFunction *fsFn = (IntelXeMTLFunction *)descriptor.fragmentFunction;

    IntelXeMTLRenderPipelineState *pso = [IntelXeMTLRenderPipelineState new];
    pso.device = self;
    pso.label = descriptor.label ?: @"IntelXeGen12PSO";
    pso.alphaBlendEnabled = descriptor.colorAttachments[0].blendingEnabled;

    const char *vsName = vsFn.name.UTF8String ?: "vertex_main";
    const char *fsName = (fsFn && fsFn.name) ? fsFn.name.UTF8String : "fragment_main";

    if (vsFn.mslSource.length > 0U) {
        pso.vertexShader = IntelXe::Gen12::compileMslSourceToGen12Isa(
            vsFn.mslSource.UTF8String, vsName, IntelXe::Gen12::ShaderStage::Vertex);
        pso.customIsaCompiled = YES;
    } else {
        pso.vertexShader = IntelXe::Gen12::compileAirToGen12Isa(
            vsName, false, nullptr,
            vsFn.rawAirData ? vsFn.rawAirData.bytes : nullptr,
            vsFn.rawAirData ? vsFn.rawAirData.length : 0U);
    }

    if (fsFn && fsFn.mslSource.length > 0U) {
        pso.fragmentShader = IntelXe::Gen12::compileMslSourceToGen12Isa(
            fsFn.mslSource.UTF8String, fsName, IntelXe::Gen12::ShaderStage::Fragment);
        pso.customIsaCompiled = YES;
    } else {
        pso.fragmentShader = IntelXe::Gen12::compileAirToGen12Isa(
            fsName, true, nullptr,
            (fsFn && fsFn.rawAirData) ? fsFn.rawAirData.bytes : nullptr,
            (fsFn && fsFn.rawAirData) ? fsFn.rawAirData.length : 0U);
    }
    pso.psUsesSampler = (pso.fragmentShader.kind == IntelXe::Gen12::BuiltinShaderKind::TexturedQuadPS ||
                         pso.fragmentShader.kind == IntelXe::Gen12::BuiltinShaderKind::AlphaCompositePS);
    return pso;
}

- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                           options:(MTLPipelineOption)options
                                                        reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection
                                                             error:(NSError * _Nullable __autoreleasing *)error {
    (void)options;
    if (reflection) *reflection = nil;
    return [self newRenderPipelineStateWithDescriptor:descriptor error:error];
}

- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                           completionHandler:(MTLNewRenderPipelineStateCompletionHandler)completionHandler {
    NSError *error = nil;
    id<MTLRenderPipelineState> pso = [self newRenderPipelineStateWithDescriptor:descriptor error:&error];
    if (completionHandler) completionHandler(pso, error);
}

- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                     options:(MTLPipelineOption)options
                           completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)completionHandler {
    NSError *error = nil;
    id<MTLRenderPipelineState> pso = [self newRenderPipelineStateWithDescriptor:descriptor options:options reflection:nil error:&error];
    if (completionHandler) completionHandler(pso, nil, error);
}

- (id<MTLLibrary>)newDefaultLibraryWithBundle:(NSBundle *)bundle error:(NSError * _Nullable __autoreleasing *)error {
    if (bundle) {
        NSURL *url = [bundle URLForResource:@"default" withExtension:@"metallib"];
        if (url) {
            return [self newLibraryWithURL:url error:error];
        }
    }
    if (error) *error = nil;
    return [self newDefaultLibrary];
}

- (IntelXeMTLLibrary *)libraryFromNSData:(NSData *)nsData label:(NSString *)label {
    if (!nsData || nsData.length == 0U) return nil;
    IntelXe::Gen12::MetalLibrarySummary sum =
        IntelXe::Gen12::inspectMetalBinary(nsData.bytes, nsData.length);
    if (!sum.isMetallib && !sum.isLlvmBitcode) return nil;

    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = label ?: @"IntelXeBinaryLibrary";
    lib.rawAirData = nsData;
    NSMutableArray<NSString *> *arr = [NSMutableArray arrayWithCapacity:sum.functionNames.size()];
    for (const auto &fn : sum.functionNames) {
        NSString *name = [NSString stringWithUTF8String:fn.c_str()];
        if (name.length > 0U) [arr addObject:name];
    }
    lib.parsedFunctionNames = arr;
    return lib;
}

- (id<MTLLibrary>)newDefaultLibrary {
    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = @"IntelXeDefaultLibrary";
    lib.supportsBuiltinShaders = YES;
    lib.parsedFunctionNames = @[@"vertex_main", @"fragment_main",
                                @"textured_quad_fragment", @"alpha_composite_fragment"];
    return lib;
}

- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError * _Nullable __autoreleasing *)error {
    (void)options;
    if (error) *error = nil;
    if (!source || source.length == 0U) {
        if (error) {
            *error = [NSError errorWithDomain:@"IntelXeMTLLibrary"
                                         code:10
                                     userInfo:@{NSLocalizedDescriptionKey: @"Empty Metal shader source."}];
        }
        return nil;
    }
    const std::string srcStr(source.UTF8String);
    const auto entries = IntelXe::Gen12::listMslEntryPoints(srcStr);
    if (entries.empty()) {
        if (error) {
            *error = [NSError errorWithDomain:@"IntelXeMTLLibrary"
                                         code:10
                                     userInfo:@{NSLocalizedDescriptionKey: @"No vertex, fragment, or kernel entry points found in MSL source."}];
        }
        return nil;
    }
    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = @"IntelXeMslSourceLibrary";
    lib.mslSource = source;
    NSMutableArray<NSString *> *names = [NSMutableArray arrayWithCapacity:entries.size()];
    NSMutableDictionary<NSString *, NSNumber *> *stageMap = [NSMutableDictionary dictionaryWithCapacity:entries.size()];
    for (const auto &e : entries) {
        NSString *n = [NSString stringWithUTF8String:e.name.c_str()];
        if (n.length > 0U) {
            [names addObject:n];
            MTLFunctionType ft = MTLFunctionTypeKernel;
            if (e.stage == IntelXe::Gen12::ShaderStage::Vertex) ft = MTLFunctionTypeVertex;
            else if (e.stage == IntelXe::Gen12::ShaderStage::Fragment) ft = MTLFunctionTypeFragment;
            stageMap[n] = @(ft);
        }
    }
    lib.parsedFunctionNames = names;
    lib.functionStageMap = stageMap;
    return lib;
}

- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    const void *bytes = nullptr;
    size_t length = 0U;
    dispatch_data_t mapped = data ? dispatch_data_create_map(data, &bytes, &length) : nullptr;
    NSData *nsData = (mapped && bytes && length > 0U)
        ? [NSData dataWithBytes:bytes length:length] : nil;
    IntelXeMTLLibrary *lib = [self libraryFromNSData:nsData label:@"IntelXeDataLibrary"];
    if (!lib && error) {
        *error = [NSError errorWithDomain:@"IntelXeMTLLibrary" code:11
                                 userInfo:@{NSLocalizedDescriptionKey:
                                     @"The supplied data is not a supported metallib or LLVM AIR bitcode module."}];
    }
    return lib;
}

- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    NSData *nsData = url ? [NSData dataWithContentsOfURL:url] : nil;
    IntelXeMTLLibrary *lib = [self libraryFromNSData:nsData label:url.lastPathComponent ?: @"IntelXeURLLibrary"];
    if (!lib && error) *error = [NSError errorWithDomain:@"IntelXeMTLLibrary" code:13
        userInfo:@{NSLocalizedDescriptionKey: @"The URL did not contain a supported metallib."}];
    return lib;
}

- (id<MTLLibrary>)newLibraryWithFile:(NSString *)filepath error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    NSData *nsData = filepath ? [NSData dataWithContentsOfFile:filepath] : nil;
    IntelXeMTLLibrary *lib = [self libraryFromNSData:nsData label:filepath.lastPathComponent ?: @"IntelXeFileLibrary"];
    if (!lib && error) *error = [NSError errorWithDomain:@"IntelXeMTLLibrary" code:14
        userInfo:@{NSLocalizedDescriptionKey: @"The file did not contain a supported metallib."}];
    return lib;
}

- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)computeFunction error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    if (!computeFunction || ![computeFunction isKindOfClass:[IntelXeMTLFunction class]]) {
        if (error) *error = [NSError errorWithDomain:@"IntelXeMTLComputePipeline" code:1
            userInfo:@{NSLocalizedDescriptionKey: @"A valid IntelXe compute function is required."}];
        return nil;
    }
    IntelXeMTLFunction *csFn = (IntelXeMTLFunction *)computeFunction;
    IntelXeMTLComputePipelineState *cpso = [IntelXeMTLComputePipelineState new];
    cpso.device = self;
    cpso.label = csFn.name ?: @"IntelXeComputePSO";
    const char *csName = csFn.name.UTF8String ?: "compute_main";
    if (csFn.mslSource.length > 0U) {
        cpso.computeShader = IntelXe::Gen12::compileMslSourceToGen12Isa(
            csFn.mslSource.UTF8String, csName, IntelXe::Gen12::ShaderStage::Compute);
    } else {
        cpso.computeShader = IntelXe::Gen12::compileAirToGen12Isa(
            csName, false, nullptr,
            csFn.rawAirData ? csFn.rawAirData.bytes : nullptr,
            csFn.rawAirData ? csFn.rawAirData.length : 0U,
            true);
    }
    return cpso;
}

- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor options:(MTLPipelineOption)options reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError * _Nullable __autoreleasing *)error {
    (void)options; (void)reflection;
    if (!descriptor) {
        if (error) *error = [NSError errorWithDomain:@"IntelXeMTLComputePipeline" code:2
            userInfo:@{NSLocalizedDescriptionKey: @"A compute pipeline descriptor is required."}];
        return nil;
    }
    return [self newComputePipelineStateWithFunction:descriptor.computeFunction error:error];
}

@end

#pragma clang diagnostic pop
