#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
STAGE_DIR="${BUILD_DIR}/IntelXeFramebuffer.kext.staging"
OUT_KEXT="${BUILD_DIR}/IntelXeFramebuffer.kext"
OBJ_DIR="${BUILD_DIR}/kext_obj"
BUILD_LOG="${BUILD_DIR}/build.log"

mkdir -p "${BUILD_DIR}"

cleanup_on_error() {
  rm -rf "${STAGE_DIR}"
}
trap cleanup_on_error ERR

echo "[IntelXe Build] Checking toolchain..."
if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "[IntelXe Build] ERROR: Host OS is $(uname -s). Native KEXT linking requires macOS (Darwin) with Apple ld64 (-kext)." >&2
  exit 1
fi

exec > >(tee "${BUILD_LOG}") 2>&1
echo "[IntelXe Build] Host: $(uname -a)"
echo "[IntelXe Build] macOS: $(sw_vers -productVersion) ($(sw_vers -buildVersion))"

for tool in clang clang++ xcrun ld otool nm file plutil; do
  if ! command -v "${tool}" >/dev/null 2>&1; then
    echo "[IntelXe Build] ERROR: Missing required tool: ${tool}" >&2
    exit 1
  fi
done

MACOS_SDK="$(xcrun --sdk macosx --show-sdk-path)"
if [[ ! -d "${MACOS_SDK}" ]]; then
  echo "[IntelXe Build] ERROR: macOS SDK not found." >&2
  exit 1
fi
echo "[IntelXe Build] SDK: ${MACOS_SDK} ($(xcrun --sdk macosx --show-sdk-version))"

if [[ ! -f "${ROOT_DIR}/external/MacKernelSDK/Headers/IOKit/IOService.h" ]]; then
  echo "[IntelXe Build] ERROR: MacKernelSDK headers missing." >&2
  exit 1
fi

KEXT_LIBS=()
if [[ -f "${MACOS_SDK}/usr/lib/libkmod.a" ]]; then
  KEXT_LIBS+=(-lkmod)
else
  echo "[IntelXe Build] ERROR: libkmod.a not found in ${MACOS_SDK}/usr/lib" >&2
  exit 1
fi

if [[ -f "${MACOS_SDK}/usr/lib/libkmodc++.a" ]]; then
  KEXT_LIBS+=(-lkmodc++)
else
  echo "[IntelXe Build] ERROR: libkmodc++.a not found in ${MACOS_SDK}/usr/lib" >&2
  exit 1
fi

if [[ -f "${MACOS_SDK}/usr/lib/libcc_kext.a" ]]; then
  KEXT_LIBS+=(-lcc_kext)
fi

CPP_SOURCES=(
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePCI.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeMMIO.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeAUX.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeEDID.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePowerWell.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePPS.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayDiagnostics.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayMode.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeFramebufferMemory.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeGGTT.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeMemoryManager.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeSurfaceManager.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeGopScanout.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeGT.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePPGTT.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeCommandSubmit.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeUserClient.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayTopology.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDPCD.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePHY.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayPipeline.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayEngine.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayBackend.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeFramebuffer.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeAccelerator.cpp"
)

rm -rf "${OBJ_DIR}" "${STAGE_DIR}" "${OUT_KEXT}"
mkdir -p "${OBJ_DIR}" "${STAGE_DIR}/Contents/MacOS"

echo "[IntelXe Build] Compiling sources..."
OBJS=()

# Compile explicit kmod_info C unit
clang -target x86_64-apple-macosx15.0 -std=c11 -mkernel \
  -isysroot "${MACOS_SDK}" \
  -DKERNEL -DAPPLE -DNeXT \
  -I"${ROOT_DIR}/external/MacKernelSDK/Headers" \
  -fno-builtin -Wall -Wextra \
  -c "${ROOT_DIR}/IntelXeFramebuffer/IntelXeKmodInfo.c" \
  -o "${OBJ_DIR}/IntelXeKmodInfo.o"
file "${OBJ_DIR}/IntelXeKmodInfo.o" | grep -q "x86_64"
nm "${OBJ_DIR}/IntelXeKmodInfo.o" | grep -q "_kmod_info" || {
  echo "[IntelXe Build] ERROR: _kmod_info missing from IntelXeKmodInfo.o" >&2
  exit 1
}
OBJS+=("${OBJ_DIR}/IntelXeKmodInfo.o")

# Compile IOKit C++ units
for src in "${CPP_SOURCES[@]}"; do
  base="$(basename "${src}" .cpp)"
  obj="${OBJ_DIR}/${base}.o"
  clang++ -target x86_64-apple-macosx15.0 -std=c++17 -mkernel -fapple-kext \
    -isysroot "${MACOS_SDK}" \
    -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
    -D__MAC_OS_X_VERSION_MIN_REQUIRED=150000 \
    -I"${ROOT_DIR}" \
    -I"${ROOT_DIR}/external/MacKernelSDK/Headers" \
    -fno-builtin -fno-exceptions -fno-rtti \
    -fno-use-cxa-atexit -fno-threadsafe-statics -fno-sized-deallocation \
    -nostdinc++ -Wall -Wextra -c "${src}" -o "${obj}"
  file "${obj}" | grep -q "x86_64"
  OBJS+=("${obj}")
done

echo "[IntelXe Build] Linking KEXT..."
clang++ -target x86_64-apple-macosx15.0 -mkernel \
  -isysroot "${MACOS_SDK}" \
  -Xlinker -kext -nostdlib "${KEXT_LIBS[@]}" \
  "${OBJS[@]}" \
  -o "${STAGE_DIR}/Contents/MacOS/IntelXeFramebuffer"

cp "${ROOT_DIR}/IntelXeFramebuffer/Info.plist" "${STAGE_DIR}/Contents/Info.plist"
plutil -lint "${STAGE_DIR}/Contents/Info.plist"

echo "[IntelXe Build] Validating Mach-O..."
file "${STAGE_DIR}/Contents/MacOS/IntelXeFramebuffer"
otool -hv "${STAGE_DIR}/Contents/MacOS/IntelXeFramebuffer"
file "${STAGE_DIR}/Contents/MacOS/IntelXeFramebuffer" | grep -q "Mach-O 64-bit kext bundle x86_64" || {
  echo "[IntelXe Build] ERROR: Output is not Mach-O 64-bit kext bundle x86_64!" >&2
  exit 1
}
otool -hv "${STAGE_DIR}/Contents/MacOS/IntelXeFramebuffer" | grep -qE "KEXT_BUNDLE|KEXT" || {
  echo "[IntelXe Build] ERROR: otool -hv did not confirm KEXT_BUNDLE!" >&2
  exit 1
}
if otool -L "${STAGE_DIR}/Contents/MacOS/IntelXeFramebuffer" | grep -E "/usr/lib|/System/Library"; then
  echo "[IntelXe Build] ERROR: Unexpected user-space dynamic library dependency!" >&2
  exit 1
fi

echo "[IntelXe Build] Validating dependencies..."
if nm -u "${STAGE_DIR}/Contents/MacOS/IntelXeFramebuffer" | grep -E "__ZdlPv|__ZdlPvm|__Znwm|__Znam|__cxa_throw|__cxa_guard"; then
  echo "[IntelXe Build] ERROR: Forbidden C++ runtime symbol found!" >&2
  exit 1
fi

mv "${STAGE_DIR}" "${OUT_KEXT}"
if command -v codesign >/dev/null 2>&1; then
  echo "[IntelXe Build] Ad-hoc signing KEXT..."
  codesign --force --sign - --timestamp=none "${OUT_KEXT}"
  codesign -dvv "${OUT_KEXT}" 2>&1 || true
fi
echo "[IntelXe Build] Build completed: ${OUT_KEXT}"

# --- Build BootKC-compatible IntelXeDiag.kext (no IOGraphicsFamily dependency) ---
DIAG_STAGE="${BUILD_DIR}/IntelXeDiag.kext.staging"
DIAG_OUT="${BUILD_DIR}/IntelXeDiag.kext"
DIAG_OBJ="${BUILD_DIR}/diag_obj"
rm -rf "${DIAG_OBJ}" "${DIAG_STAGE}" "${DIAG_OUT}"
mkdir -p "${DIAG_OBJ}" "${DIAG_STAGE}/Contents/MacOS"

DIAG_OBJS=()
clang -target x86_64-apple-macosx15.0 -std=c11 -mkernel \
  -isysroot "${MACOS_SDK}" \
  -DINTELXE_DIAG_ONLY -DKERNEL -DAPPLE -DNeXT \
  -I"${ROOT_DIR}/external/MacKernelSDK/Headers" \
  -fno-builtin -Wall -Wextra \
  -c "${ROOT_DIR}/IntelXeFramebuffer/IntelXeKmodInfo.c" \
  -o "${DIAG_OBJ}/IntelXeKmodInfo.o"
DIAG_OBJS+=("${DIAG_OBJ}/IntelXeKmodInfo.o")

DIAG_SOURCES=(
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePCI.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeMMIO.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeAUX.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDPCD.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePHY.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayTopology.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePowerWell.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXePPS.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayDiagnostics.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeGGTT.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeMemoryManager.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeSurfaceManager.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeGopScanout.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeDisplayMode.cpp"
  "${ROOT_DIR}/IntelXeFramebuffer/IntelXeEDID.cpp"
)

for src in "${DIAG_SOURCES[@]}"; do
  base="$(basename "${src}" .cpp)"
  obj="${DIAG_OBJ}/${base}.o"
  clang++ -target x86_64-apple-macosx15.0 -std=c++17 -mkernel -fapple-kext \
    -isysroot "${MACOS_SDK}" \
    -DINTELXE_DIAG_ONLY -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
    -D__MAC_OS_X_VERSION_MIN_REQUIRED=150000 \
    -I"${ROOT_DIR}" \
    -I"${ROOT_DIR}/external/MacKernelSDK/Headers" \
    -fno-builtin -fno-exceptions -fno-rtti \
    -fno-use-cxa-atexit -fno-threadsafe-statics -fno-sized-deallocation \
    -nostdinc++ -Wall -Wextra -c "${src}" -o "${obj}"
  DIAG_OBJS+=("${obj}")
done

clang++ -target x86_64-apple-macosx15.0 -mkernel \
  -isysroot "${MACOS_SDK}" \
  -Xlinker -kext -nostdlib "${KEXT_LIBS[@]}" \
  "${DIAG_OBJS[@]}" \
  -o "${DIAG_STAGE}/Contents/MacOS/IntelXeDiag"
cp "${ROOT_DIR}/IntelXeFramebuffer/Info-diag.plist" "${DIAG_STAGE}/Contents/Info.plist"
plutil -lint "${DIAG_STAGE}/Contents/Info.plist"
mv "${DIAG_STAGE}" "${DIAG_OUT}"
if command -v codesign >/dev/null 2>&1; then
  codesign --force --sign - --timestamp=none "${DIAG_OUT}"
fi
echo "[IntelXe Build] Build completed: ${DIAG_OUT}"
