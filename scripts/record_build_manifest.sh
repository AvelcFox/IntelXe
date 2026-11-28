#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
mkdir -p "${BUILD_DIR}"

DATE_UTC="$(date -u +"%Y-%m-%dT%H:%M:%SZ")"
OS_NAME="$(uname -s)"
KERNEL_REL="$(uname -r)"
ARCH_NAME="$(uname -m)"
MACKERNELSDK_REV="$(git -C "${ROOT_DIR}/external/MacKernelSDK" rev-parse --short HEAD 2>/dev/null || echo "unknown")"

cat > "${BUILD_DIR}/environment-report.txt" <<EOF
Timestamp (UTC): ${DATE_UTC}
Host OS: ${OS_NAME}
Kernel: ${KERNEL_REL}
Architecture: ${ARCH_NAME}
Repository: ${ROOT_DIR}
MacKernelSDK Commit: ${MACKERNELSDK_REV}
EOF

cat > "${BUILD_DIR}/toolchain-manifest.txt" <<EOF
Timestamp (UTC): ${DATE_UTC}
clang++: $(clang++ --version | head -n 1)
cmake: $(cmake --version | head -n 1)
ninja: $(ninja --version 2>/dev/null || echo "N/A")
ld64.lld: $(ld64.lld --version 2>/dev/null | head -n 1 || echo "N/A")
Apple ld64 (-kext): $(if command -v xcrun >/dev/null 2>&1; then xcrun ld -v 2>&1 | head -n 1; else echo "NOT AVAILABLE ON LINUX"; fi)
macOS SDK: $(if command -v xcrun >/dev/null 2>&1; then xcrun --sdk macosx --show-sdk-version 2>/dev/null || echo "N/A"; else echo "NOT AVAILABLE ON LINUX"; fi)
EOF

{
  echo "Timestamp (UTC): ${DATE_UTC}"
  echo "=== Mach-O Object Files ==="
  for obj in "${BUILD_DIR}"/CMakeFiles/IntelXeFramebufferObj.dir/IntelXeFramebuffer/*.o; do
    if [[ -f "${obj}" ]]; then
      file "${obj}"
    fi
  done
} > "${BUILD_DIR}/object-manifest.txt"

(
  cd "${ROOT_DIR}"
  sha256sum \
    CMakeLists.txt \
    scripts/build_macos_kext.sh \
    Shared/*.hpp \
    IntelXeFramebuffer/*.hpp \
    IntelXeFramebuffer/*.cpp \
    IntelXeFramebuffer/Info.plist \
    build/CMakeFiles/IntelXeFramebufferObj.dir/IntelXeFramebuffer/*.o \
    > "${BUILD_DIR}/checksums.sha256"
)

echo "Generated reproducibility manifests in ${BUILD_DIR}/"
