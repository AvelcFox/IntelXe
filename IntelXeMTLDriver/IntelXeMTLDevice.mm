#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <objc/runtime.h>
#import <os/log.h>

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

@interface MTLIOAccelBuffer : NSObject
- (instancetype)initWithDevice:(MTLIOAccelDevice *)device pointer:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options sysMemSize:(NSUInteger)sysMemSize vidMemSize:(NSUInteger)vidMemSize args:(void *)args argsSize:(uint32_t)argsSize deallocator:(void (^)(void *, NSUInteger))deallocator;
@end

@interface MTLIOAccelTexture : NSObject
- (instancetype)initWithDevice:(MTLIOAccelDevice *)device descriptor:(MTLTextureDescriptor *)descriptor iosurface:(IOSurfaceRef)iosurface plane:(NSUInteger)plane field:(NSUInteger)field args:(void *)args argsSize:(uint32_t)argsSize;
@end

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wprotocol"

// ============================================================================
// IntelXeMTLRenderPipelineState
// ============================================================================

@interface IntelXeMTLRenderPipelineState : NSObject <MTLRenderPipelineState>
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, copy) NSString *label;
@property (nonatomic, assign) IntelXe::Gen12::CompiledGen12Shader vertexShader;
@property (nonatomic, assign) IntelXe::Gen12::CompiledGen12Shader fragmentShader;
@end

@implementation IntelXeMTLRenderPipelineState
@end

// ============================================================================
// IntelXeMTLRenderCommandEncoder
// ============================================================================

@interface IntelXeMTLRenderCommandEncoder : MTLIOAccelRenderCommandEncoder <MTLRenderCommandEncoder> {
    IntelXe::Gen12::Gen12BatchBuilder _batch;
    __strong IntelXeMTLRenderPipelineState *_pipeline;
}
- (const IntelXe::Gen12::Gen12BatchBuilder &)batchBuilder;
@end

@implementation IntelXeMTLRenderCommandEncoder

- (instancetype)initWithCommandBuffer:(MTLIOAccelCommandBuffer *)commandBuffer
                           descriptor:(MTLRenderPassDescriptor *)descriptor {
    self = [super initWithCommandBuffer:commandBuffer descriptor:descriptor];
    if (self) {
        _batch.emitPipelineSelect3D();
        _batch.emitViewportAndRasterDefaults(1920U, 1080U);
    }
    return self;
}

- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipelineState {
    if ([pipelineState isKindOfClass:[IntelXeMTLRenderPipelineState class]]) {
        _pipeline = (IntelXeMTLRenderPipelineState *)pipelineState;
    }
}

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
    [super endEncoding];
}

- (const IntelXe::Gen12::Gen12BatchBuilder &)batchBuilder {
    return _batch;
}

@end

// ============================================================================
// IntelXeMTLBlitCommandEncoder
// ============================================================================

@interface IntelXeMTLBlitCommandEncoder : MTLIOAccelBlitCommandEncoder <MTLBlitCommandEncoder> {
    IntelXe::Gen12::Gen12BatchBuilder _batch;
}
@end

@implementation IntelXeMTLBlitCommandEncoder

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

- (void)endEncoding {
    _batch.emitBatchEnd();
    [super endEncoding];
}

@end

// ============================================================================
// IntelXeMTLCommandBuffer
// ============================================================================

@interface IntelXeMTLCommandBuffer : MTLIOAccelCommandBuffer <MTLCommandBuffer>
@end

@implementation IntelXeMTLCommandBuffer

- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)descriptor {
    return (id<MTLRenderCommandEncoder>)[[IntelXeMTLRenderCommandEncoder alloc] initWithCommandBuffer:self descriptor:descriptor];
}

- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
    return (id<MTLBlitCommandEncoder>)[[IntelXeMTLBlitCommandEncoder alloc] initWithCommandBuffer:self];
}

@end

// ============================================================================
// IntelXeMTLCommandQueue
// ============================================================================

@interface IntelXeMTLCommandQueue : MTLIOAccelCommandQueue <MTLCommandQueue>
@end

@implementation IntelXeMTLCommandQueue

- (id<MTLCommandBuffer>)commandBuffer {
    return (id<MTLCommandBuffer>)[[IntelXeMTLCommandBuffer alloc] initWithQueue:self retainedReferences:YES];
}

- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences {
    return (id<MTLCommandBuffer>)[[IntelXeMTLCommandBuffer alloc] initWithQueue:self retainedReferences:NO];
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

- (BOOL)isLowPower {
    return YES;
}

- (BOOL)isHeadless {
    return NO;
}

- (BOOL)isRemovable {
    return NO;
}

- (BOOL)hasUnifiedMemory {
    return YES;
}

- (uint64_t)recommendedMaxWorkingSetSize {
    return 1536ULL * 1024ULL * 1024ULL;
}

- (NSUInteger)maxBufferLength {
    return 256ULL * 1024ULL * 1024ULL;
}

- (MTLSize)maxThreadsPerThreadgroup {
    return MTLSizeMake(1024, 1024, 64);
}

- (NSUInteger)maxThreadgroupMemoryLength {
    return 32768;
}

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
    return (id<MTLCommandQueue>)[[IntelXeMTLCommandQueue alloc] initWithDevice:self descriptor:descriptor];
}

- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                             error:(NSError * _Nullable __autoreleasing *)error {
    if (error) {
        *error = nil;
    }
    IntelXeMTLRenderPipelineState *pso = [IntelXeMTLRenderPipelineState new];
    pso.device = (id<MTLDevice>)self;
    pso.label = descriptor.label ?: @"IntelXeGen12PSO";
    const char *vsName = descriptor.vertexFunction.name.UTF8String;
    const char *fsName = descriptor.fragmentFunction.name.UTF8String;
    pso.vertexShader = IntelXe::Gen12::compileMetalFunctionToGen12(vsName, false);
    pso.fragmentShader = IntelXe::Gen12::compileMetalFunctionToGen12(fsName, true);
    return (id<MTLRenderPipelineState>)pso;
}

@end

#pragma clang diagnostic pop
