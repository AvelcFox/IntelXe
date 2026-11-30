#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <objc/runtime.h>
#import <os/log.h>
#include <cstdlib>
#include <cstring>

#include "IntelXeGen12Pipeline.hpp"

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
    MTLResourceOptions _options;
    BOOL _ownsStorage;
    void (^_deallocator)(void *, NSUInteger);
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithDevice:(id<MTLDevice>)device length:(NSUInteger)length options:(MTLResourceOptions)options;
- (instancetype)initWithDevice:(id<MTLDevice>)device bytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options;
- (instancetype)initWithDevice:(id<MTLDevice>)device bytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *, NSUInteger))deallocator;
@end

@implementation IntelXeMTLBuffer

- (instancetype)initWithDevice:(id<MTLDevice>)device length:(NSUInteger)length options:(MTLResourceOptions)options {
    self = [super init];
    if (self) {
        _device = device;
        _length = length;
        _options = options;
        _ownsStorage = YES;
        size_t allocSize = (length > 0) ? ((length + 4095U) & ~4095U) : 4096U;
        if (posix_memalign(&_storage, 4096U, allocSize) != 0) {
            return nil;
        }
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
        _storage = pointer;
        _length = length;
        _options = options;
        _ownsStorage = NO;
        _deallocator = [deallocator copy];
    }
    return self;
}

- (void)dealloc {
    if (_deallocator && _storage) {
        _deallocator(_storage, _length);
    } else if (_ownsStorage && _storage) {
        free(_storage);
    }
    _storage = nullptr;
}

- (void *)contents { return _storage; }
- (NSUInteger)length { return _length; }
- (uint64_t)gpuAddress { return (uint64_t)(uintptr_t)_storage; }
- (MTLStorageMode)storageMode { return (MTLStorageMode)((_options >> 4) & 0xF); }
- (MTLCPUCacheMode)cpuCacheMode { return (MTLCPUCacheMode)(_options & 0xF); }
- (MTLResourceOptions)resourceOptions { return _options; }
- (NSUInteger)allocatedSize { return (_length + 4095U) & ~4095U; }
- (void)didModifyRange:(NSRange)range { (void)range; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { return state; }

@end

// ============================================================================
// IntelXeMTLTexture (supports both heap-backed and IOSurface-backed textures)
// ============================================================================

@interface IntelXeMTLTexture : NSObject <MTLTexture> {
    IOSurfaceRef _iosurface;
    NSUInteger _iosurfacePlane;
    void *_heapPixels;
    NSUInteger _bytesPerRow;
    NSUInteger _bytesPerPixel;
    MTLTextureDescriptor *_desc;
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLTextureDescriptor *)desc iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane;
- (void)clearWithColor:(MTLClearColor)color;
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
        default:
            return 4; // BGRA8Unorm, RGBA8Unorm, RGB10A2Unorm, etc.
    }
}

@implementation IntelXeMTLTexture

- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLTextureDescriptor *)desc iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane {
    self = [super init];
    if (self) {
        _device = device;
        _desc = [desc copy];
        _iosurfacePlane = plane;
        _bytesPerPixel = bytesPerPixelForFormat(desc.pixelFormat);
        if (surface) {
            CFRetain(surface);
            _iosurface = surface;
            _bytesPerRow = IOSurfaceGetBytesPerRowOfPlane(surface, plane);
            if (_bytesPerRow == 0) {
                _bytesPerRow = IOSurfaceGetBytesPerRow(surface);
            }
        } else {
            _bytesPerRow = ((desc.width * _bytesPerPixel) + 63U) & ~63U;
            size_t total = _bytesPerRow * (desc.height > 0 ? desc.height : 1U) * (desc.depth > 0 ? desc.depth : 1U);
            if (total == 0) total = 4096U;
            if (posix_memalign(&_heapPixels, 4096U, (total + 4095U) & ~4095U) != 0) {
                return nil;
            }
            memset(_heapPixels, 0, total);
        }
    }
    return self;
}

- (void)dealloc {
    if (_iosurface) {
        CFRelease(_iosurface);
        _iosurface = nullptr;
    }
    if (_heapPixels) {
        free(_heapPixels);
        _heapPixels = nullptr;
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
        IOSurfaceLock(_iosurface, 0, nullptr);
        base = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane);
        if (!base) base = (uint8_t *)IOSurfaceGetBaseAddress(_iosurface);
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
    (void)level;
    if (!pixelBytes) return;
    uint8_t *base = nullptr;
    if (_iosurface) {
        IOSurfaceLock(_iosurface, 0, nullptr);
        base = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane);
        if (!base) base = (uint8_t *)IOSurfaceGetBaseAddress(_iosurface);
    } else {
        base = (uint8_t *)_heapPixels;
    }
    if (base) {
        NSUInteger rowBytes = region.size.width * _bytesPerPixel;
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

- (void)getBytes:(void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow fromRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level {
    (void)level;
    if (!pixelBytes) return;
    uint8_t *base = nullptr;
    if (_iosurface) {
        IOSurfaceLock(_iosurface, kIOSurfaceLockReadOnly, nullptr);
        base = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(_iosurface, _iosurfacePlane);
        if (!base) base = (uint8_t *)IOSurfaceGetBaseAddress(_iosurface);
    } else {
        base = (uint8_t *)_heapPixels;
    }
    if (base) {
        NSUInteger rowBytes = region.size.width * _bytesPerPixel;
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
- (IOSurfaceRef)iosurface { return _iosurface; }
- (NSUInteger)iosurfacePlane { return _iosurfacePlane; }
- (BOOL)isFramebufferOnly { return NO; }
- (BOOL)isShareable { return _iosurface != nullptr; }
- (NSUInteger)allocatedSize { return _bytesPerRow * _desc.height; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { return state; }

- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat {
    MTLTextureDescriptor *d = [_desc copy];
    d.pixelFormat = pixelFormat;
    return [[IntelXeMTLTexture alloc] initWithDevice:_device descriptor:d iosurface:_iosurface plane:_iosurfacePlane];
}

@end

// ============================================================================
// Pipeline / Sampler / DepthStencil States
// ============================================================================

@interface IntelXeMTLRenderPipelineState : NSObject <MTLRenderPipelineState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) IntelXe::Gen12::CompiledGen12Shader vertexShader;
@property (nonatomic, assign) IntelXe::Gen12::CompiledGen12Shader fragmentShader;
@end

@implementation IntelXeMTLRenderPipelineState
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 1024; }
- (BOOL)threadgroupSizeMatchesTileSize { return NO; }
- (NSUInteger)imageblockSampleLength { return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
@end

@interface IntelXeMTLSamplerState : NSObject <MTLSamplerState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@end
@implementation IntelXeMTLSamplerState
@end

@interface IntelXeMTLDepthStencilState : NSObject <MTLDepthStencilState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@end
@implementation IntelXeMTLDepthStencilState
@end

// ============================================================================
// IntelXeMTLFunction / IntelXeMTLLibrary / IntelXeMTLComputePipelineState
// ============================================================================

@interface IntelXeMTLFunction : NSObject <MTLFunction>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) MTLFunctionType functionType;
@end

@implementation IntelXeMTLFunction
- (NSArray<MTLVertexAttribute *> *)vertexAttributes { return @[]; }
- (NSArray<MTLAttribute *> *)stageInputAttributes { return @[]; }
- (NSDictionary<NSString *, MTLFunctionConstant *> *)functionConstantsDictionary { return @{}; }
@end

@interface IntelXeMTLLibrary : NSObject <MTLLibrary>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@end

@implementation IntelXeMTLLibrary
- (NSArray<NSString *> *)functionNames { return @[@"vertex_main", @"fragment_main", @"compute_main"]; }
- (NSArray<NSString *> *)externFunctionNames { return @[]; }
- (NSString *)installName { return nil; }
- (NSString *)overrideTriple { return nil; }
- (void)setOverrideTriple:(NSString *)triple { (void)triple; }
- (MTLLibraryType)type { return MTLLibraryTypeExecutable; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)functionName {
    IntelXeMTLFunction *fn = [IntelXeMTLFunction new];
    fn.device = _device;
    fn.name = functionName ?: @"main";
    if ([fn.name containsString:@"vert"] || [fn.name containsString:@"vs"]) {
        fn.functionType = MTLFunctionTypeVertex;
    } else if ([fn.name containsString:@"frag"] || [fn.name containsString:@"fs"] || [fn.name containsString:@"ps"]) {
        fn.functionType = MTLFunctionTypeFragment;
    } else {
        fn.functionType = MTLFunctionTypeKernel;
    }
    return fn;
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)constantValues error:(NSError * _Nullable __autoreleasing *)error {
    (void)constantValues;
    if (error) *error = nil;
    return [self newFunctionWithName:name];
}
- (void)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)constantValues completionHandler:(void (^)(id<MTLFunction> _Nullable, NSError * _Nullable))completionHandler {
    (void)constantValues;
    if (completionHandler) completionHandler([self newFunctionWithName:name], nil);
}
@end

@interface IntelXeMTLComputePipelineState : NSObject <MTLComputePipelineState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@end

@implementation IntelXeMTLComputePipelineState
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 1024; }
- (NSUInteger)threadExecutionWidth { return 16; }
- (NSUInteger)staticThreadgroupMemoryLength { return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
@end

@interface IntelXeMTLComputeCommandEncoder : NSObject <MTLComputeCommandEncoder>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@end

@implementation IntelXeMTLComputeCommandEncoder
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state { (void)state; }
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)buffer; (void)offset; (void)index; }
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index { (void)bytes; (void)length; (void)index; }
- (void)setTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index { (void)texture; (void)index; }
- (void)setSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index { (void)sampler; (void)index; }
- (void)dispatchThreadgroups:(MTLSize)threadgroupsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup { (void)threadgroupsPerGrid; (void)threadsPerThreadgroup; }
- (void)dispatchThreads:(MTLSize)threadsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup { (void)threadsPerGrid; (void)threadsPerThreadgroup; }
- (void)endEncoding {}
@end

// ============================================================================
// IntelXeMTLRenderCommandEncoder
// ============================================================================

@interface IntelXeMTLRenderCommandEncoder : NSObject <MTLRenderCommandEncoder> {
    IntelXe::Gen12::Gen12BatchBuilder _batch;
    __strong IntelXeMTLRenderPipelineState *_pipeline;
    __strong MTLRenderPassDescriptor *_passDesc;
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLRenderPassDescriptor *)descriptor;
- (const IntelXe::Gen12::Gen12BatchBuilder &)batchBuilder;
@end

@implementation IntelXeMTLRenderCommandEncoder

- (instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLRenderPassDescriptor *)descriptor {
    self = [super init];
    if (self) {
        _device = device;
        _passDesc = descriptor;
        _batch.emitPipelineSelect3D();
        uint32_t w = 1920U, h = 1080U;
        if (descriptor && descriptor.colorAttachments[0].texture) {
            id<MTLTexture> tex = descriptor.colorAttachments[0].texture;
            w = (uint32_t)tex.width;
            h = (uint32_t)tex.height;
            if (descriptor.colorAttachments[0].loadAction == MTLLoadActionClear &&
                [tex isKindOfClass:[IntelXeMTLTexture class]]) {
                [(IntelXeMTLTexture *)tex clearWithColor:descriptor.colorAttachments[0].clearColor];
            }
        }
        _batch.emitViewportAndRasterDefaults(w, h);
    }
    return self;
}

- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipelineState {
    if ([pipelineState isKindOfClass:[IntelXeMTLRenderPipelineState class]]) {
        _pipeline = (IntelXeMTLRenderPipelineState *)pipelineState;
    }
}

- (void)setViewport:(MTLViewport)viewport { (void)viewport; }
- (void)setScissorRect:(MTLScissorRect)rect { (void)rect; }
- (void)setCullMode:(MTLCullMode)cullMode { (void)cullMode; }
- (void)setFrontFacingWinding:(MTLWinding)frontFacingWinding { (void)frontFacingWinding; }
- (void)setDepthStencilState:(id<MTLDepthStencilState>)depthStencilState { (void)depthStencilState; }
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)buffer; (void)offset; (void)index; }
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index { (void)bytes; (void)length; (void)index; }
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)buffer; (void)offset; (void)index; }
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index { (void)bytes; (void)length; (void)index; }
- (void)setFragmentTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index { (void)texture; (void)index; }
- (void)setFragmentSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index { (void)sampler; (void)index; }

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount
         instanceCount:(NSUInteger)instanceCount {
    uint32_t gen12Topo = 4U; // 3DPRIM_TRILIST
    if (primitiveType == MTLPrimitiveTypeTriangleStrip) {
        gen12Topo = 5U;
    } else if (primitiveType == MTLPrimitiveTypeLine) {
        gen12Topo = 2U;
    } else if (primitiveType == MTLPrimitiveTypePoint) {
        gen12Topo = 1U;
    }
    _batch.emitDrawPrimitive((uint32_t)vertexCount, (uint32_t)instanceCount,
                             (uint32_t)vertexStart, gen12Topo);
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount {
    [self drawPrimitives:primitiveType vertexStart:vertexStart vertexCount:vertexCount instanceCount:1];
}

- (void)endEncoding {
    _batch.emitPipeControlFlush(0ULL, 0U);
    _batch.emitBatchEnd();
}

- (const IntelXe::Gen12::Gen12BatchBuilder &)batchBuilder {
    return _batch;
}

@end

// ============================================================================
// IntelXeMTLBlitCommandEncoder
// ============================================================================

@interface IntelXeMTLBlitCommandEncoder : NSObject <MTLBlitCommandEncoder> {
    IntelXe::Gen12::Gen12BatchBuilder _batch;
}
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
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
        return;
    }
    memset((uint8_t *)buffer.contents + range.location, value, range.length);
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
        return;
    }
    memmove((uint8_t *)destinationBuffer.contents + destinationOffset,
            (const uint8_t *)sourceBuffer.contents + sourceOffset,
            size);
}

- (void)synchronizeResource:(id<MTLResource>)resource { (void)resource; }

- (void)endEncoding {
    _batch.emitBatchEnd();
}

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
}
@property (nonatomic, copy) NSString *label;
- (instancetype)initWithQueue:(id<MTLCommandQueue>)queue device:(id<MTLDevice>)device;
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
    }
    return self;
}

- (id<MTLDevice>)device { return _device; }
- (id<MTLCommandQueue>)commandQueue { return _queue; }
- (BOOL)retainedReferences { return YES; }
- (MTLCommandBufferStatus)status { return _status; }
- (NSError *)error { return nil; }

- (void)enqueue {
    if (_status == MTLCommandBufferStatusNotEnqueued) {
        _status = MTLCommandBufferStatusEnqueued;
    }
}

- (void)addScheduledHandler:(MTLCommandBufferHandler)block {
    if (block) [_scheduledHandlers addObject:[block copy]];
}

- (void)addCompletedHandler:(MTLCommandBufferHandler)block {
    if (block) [_completedHandlers addObject:[block copy]];
}

- (void)presentDrawable:(id<MTLDrawable>)drawable {
    if (drawable) [drawable present];
}

- (void)commit {
    _status = MTLCommandBufferStatusCommitted;
    _status = MTLCommandBufferStatusScheduled;
    for (MTLCommandBufferHandler h in _scheduledHandlers) {
        h(self);
    }
    [_scheduledHandlers removeAllObjects];
    _status = MTLCommandBufferStatusCompleted;
    for (MTLCommandBufferHandler h in _completedHandlers) {
        h(self);
    }
    [_completedHandlers removeAllObjects];
}

- (void)waitUntilScheduled {}
- (void)waitUntilCompleted {}

- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)descriptor {
    return [[IntelXeMTLRenderCommandEncoder alloc] initWithDevice:_device descriptor:descriptor];
}

- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
    return [[IntelXeMTLBlitCommandEncoder alloc] initWithDevice:_device];
}

- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
    IntelXeMTLComputeCommandEncoder *enc = [IntelXeMTLComputeCommandEncoder new];
    enc.device = _device;
    return enc;
}

- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDispatchType:(MTLDispatchType)dispatchType {
    (void)dispatchType;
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
    return [[IntelXeMTLCommandBuffer alloc] initWithQueue:self device:_xeDevice];
}

@end

// ============================================================================
// IntelXeMTLDevice (NSPrincipalClass for IntelXeMTLDriver.bundle)
// ============================================================================

@interface IntelXeMTLDevice : MTLIOAccelDevice <MTLDevice>
@end

@implementation IntelXeMTLDevice

+ (void)load {
    Protocol *spiProto = objc_getProtocol("MTLDeviceSPI");
    if (spiProto) {
        class_addProtocol(self, spiProto);
    }
}

- (instancetype)initWithAcceleratorPort:(io_service_t)acceleratorPort {
    self = [super initWithAcceleratorPort:acceleratorPort];
    if (self) {
        os_log(OS_LOG_DEFAULT, "[IntelXeMTL] IntelXeMTLDevice initialized (port=0x%x, regID=0x%llx)",
               acceleratorPort, (unsigned long long)[self registryID]);
    }
    return self;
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
    fprintf(stderr, "[IntelXeMTL] MISSING SELECTOR on IntelXeMTLDevice: %s\n", sel_getName(aSelector));
    fflush(stderr);
    [super doesNotRecognizeSelector:aSelector];
}

- (BOOL)isLowPower { return YES; }
- (BOOL)isHeadless { return NO; }
- (BOOL)isRemovable { return NO; }
- (BOOL)hasUnifiedMemory { return YES; }
- (uint64_t)recommendedMaxWorkingSetSize { return 1536ULL * 1024ULL * 1024ULL; }
- (NSUInteger)maxBufferLength { return 256ULL * 1024ULL * 1024ULL; }
- (MTLSize)maxThreadsPerThreadgroup { return MTLSizeMake(1024, 1024, 64); }
- (NSUInteger)maxThreadgroupMemoryLength { return 32768; }

- (BOOL)supportsFamily:(MTLGPUFamily)gpuFamily {
    switch (gpuFamily) {
        case MTLGPUFamilyCommon1:
        case MTLGPUFamilyCommon2:
        case MTLGPUFamilyCommon3:
        case MTLGPUFamilyMac2:
            return YES;
        default:
            return NO;
    }
}

- (BOOL)supportsFeatureSet:(MTLFeatureSet)featureSet {
    (void)featureSet;
    return YES;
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
    (void)slice;
    return [[IntelXeMTLTexture alloc] initWithDevice:self descriptor:descriptor iosurface:iosurface plane:plane];
}

- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)descriptor {
    IntelXeMTLSamplerState *s = [IntelXeMTLSamplerState new];
    s.device = self;
    s.label = descriptor.label;
    return s;
}

- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)descriptor {
    IntelXeMTLDepthStencilState *ds = [IntelXeMTLDepthStencilState new];
    ds.device = self;
    ds.label = descriptor.label;
    return ds;
}

- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                             error:(NSError * _Nullable __autoreleasing *)error {
    if (error) {
        *error = nil;
    }
    IntelXeMTLRenderPipelineState *pso = [IntelXeMTLRenderPipelineState new];
    pso.device = self;
    pso.label = descriptor.label ?: @"IntelXeGen12PSO";
    const char *vsName = descriptor.vertexFunction.name.UTF8String;
    const char *fsName = descriptor.fragmentFunction.name.UTF8String;
    pso.vertexShader = IntelXe::Gen12::compileMetalFunctionToGen12(vsName, false);
    pso.fragmentShader = IntelXe::Gen12::compileMetalFunctionToGen12(fsName, true);
    return pso;
}

- (id<MTLLibrary>)newDefaultLibrary {
    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = @"IntelXeDefaultLibrary";
    return lib;
}

- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError * _Nullable __autoreleasing *)error {
    (void)source; (void)options;
    if (error) *error = nil;
    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = @"IntelXeSourceLibrary";
    return lib;
}

- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError * _Nullable __autoreleasing *)error {
    (void)data;
    if (error) *error = nil;
    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = @"IntelXeDataLibrary";
    return lib;
}

- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = url.lastPathComponent ?: @"IntelXeURLLibrary";
    return lib;
}

- (id<MTLLibrary>)newLibraryWithFile:(NSString *)filepath error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    IntelXeMTLLibrary *lib = [IntelXeMTLLibrary new];
    lib.device = self;
    lib.label = filepath.lastPathComponent ?: @"IntelXeFileLibrary";
    return lib;
}

- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)computeFunction error:(NSError * _Nullable __autoreleasing *)error {
    if (error) *error = nil;
    IntelXeMTLComputePipelineState *pso = [IntelXeMTLComputePipelineState new];
    pso.device = self;
    pso.label = computeFunction.name ?: @"IntelXeComputePSO";
    return pso;
}

- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor options:(MTLPipelineOption)options reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError * _Nullable __autoreleasing *)error {
    (void)options; (void)reflection;
    return [self newComputePipelineStateWithFunction:descriptor.computeFunction error:error];
}

@end

#pragma clang diagnostic pop
