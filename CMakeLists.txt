cmake_minimum_required(VERSION 3.20)
project(IntelXe LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(MACKERNELSDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/MacKernelSDK"
    CACHE PATH "Path to MacKernelSDK")

if(NOT EXISTS "${MACKERNELSDK_DIR}/Headers/IOKit/IOService.h")
    message(FATAL_ERROR "MacKernelSDK not found at ${MACKERNELSDK_DIR}")
endif()

# Compile Mach-O x86_64 kernel object files on Linux using clang++ + MacKernelSDK.
# Note: Final MH_KEXT_BUNDLE linking requires Apple ld64 (-kext) via osxcross or macOS Xcode.
add_library(IntelXeFramebufferObj OBJECT
    IntelXeFramebuffer/IntelXePCI.cpp
    IntelXeFramebuffer/IntelXeMMIO.cpp
    IntelXeFramebuffer/IntelXeAUX.cpp
    IntelXeFramebuffer/IntelXeEDID.cpp
    IntelXeFramebuffer/IntelXePowerWell.cpp
    IntelXeFramebuffer/IntelXePPS.cpp
    IntelXeFramebuffer/IntelXeDisplayDiagnostics.cpp
    IntelXeFramebuffer/IntelXeDisplayMode.cpp
    IntelXeFramebuffer/IntelXeFramebufferMemory.cpp
    IntelXeFramebuffer/IntelXeGGTT.cpp
    IntelXeFramebuffer/IntelXeMemoryManager.cpp
    IntelXeFramebuffer/IntelXeSurfaceManager.cpp
    IntelXeFramebuffer/IntelXeGopScanout.cpp
    IntelXeFramebuffer/IntelXeGT.cpp
    IntelXeFramebuffer/IntelXePPGTT.cpp
    IntelXeFramebuffer/IntelXeCommandSubmit.cpp
    IntelXeFramebuffer/IntelXeUserClient.cpp
    IntelXeFramebuffer/IntelXeDisplayTopology.cpp
    IntelXeFramebuffer/IntelXeDPCD.cpp
    IntelXeFramebuffer/IntelXePHY.cpp
    IntelXeFramebuffer/IntelXeDisplayPipeline.cpp
    IntelXeFramebuffer/IntelXeDisplayEngine.cpp
    IntelXeFramebuffer/IntelXeDisplayBackend.cpp
    IntelXeFramebuffer/IntelXeFramebuffer.cpp
    IntelXeFramebuffer/IntelXeAccelerator.cpp
)

target_include_directories(IntelXeFramebufferObj PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${MACKERNELSDK_DIR}/Headers"
)

target_compile_definitions(IntelXeFramebufferObj PRIVATE
    KERNEL
    KERNEL_PRIVATE
    DRIVER_PRIVATE
    APPLE
    NeXT
    __MAC_OS_X_VERSION_MIN_REQUIRED=150000
)

target_compile_options(IntelXeFramebufferObj PRIVATE
    --target=x86_64-apple-darwin24
    -mkernel
    -fno-builtin
    -fno-exceptions
    -fno-rtti
    -fno-use-cxa-atexit
    -fno-threadsafe-statics
    -fno-sized-deallocation
    -nostdinc++
    -Wall
    -Wextra
)


# Host-side structural tests for Gen12 command encoding and RCS batch validation.
enable_testing()
add_executable(test_gen12_pipeline
    tests/test_gen12_pipeline.cpp
    IntelXeMTLDriver/IntelXeGen12Pipeline.cpp
    IntelXeMTLDriver/IntelXeGen12Isa.cpp
)
target_include_directories(test_gen12_pipeline PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(test_gen12_pipeline PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME gen12_pipeline_encoding COMMAND test_gen12_pipeline)
