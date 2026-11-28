#!/usr/bin/env bash
set -euo pipefail

# Controlled linker experiment (Stage 2.4.2.8 Stage D) on macOS 15.x
# Does NOT touch IntelXe sources.

WORK="/tmp/intelxe_ld_exp"
rm -rf "${WORK}"
mkdir -p "${WORK}"

SDK="$(xcrun --sdk macosx --show-sdk-path)"
OUT_LOG="${1:-build/ld-experiment.txt}"
mkdir -p "$(dirname "${OUT_LOG}")"

cat > "${WORK}/kmod_min.c" <<'EOF'
#include <mach/kmod.h>
extern kern_return_t _start(kmod_info_t *ki, void *data);
extern kern_return_t _stop(kmod_info_t *ki, void *data);
__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t  *_antimain = 0;
__private_extern__ int _kext_apple_cc__ = __APPLE_CC__;
KMOD_EXPLICIT_DECL(org.intelxe.exp, "1.0.0", _start, _stop)
EOF

cat > "${WORK}/main.c" <<'EOF'
extern int resolved_helper(void);
extern int external_kpi_sym(int x);
static int local_fn(int x) { return x + 1; }
int exported_fn(int x) { return local_fn(x) + resolved_helper() + external_kpi_sym(x); }
EOF

cat > "${WORK}/helper.c" <<'EOF'
int resolved_helper(void) { return 42; }
EOF

cat > "${WORK}/missing_only.c" <<'EOF'
extern int missing_sym(void);
int call_missing(void) { return missing_sym(); }
EOF

clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -DKERNEL -c "${WORK}/kmod_min.c" -o "${WORK}/kmod_min.o"
clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -c "${WORK}/main.c" -o "${WORK}/main.o"
clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -c "${WORK}/helper.c" -o "${WORK}/helper.o"
clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -c "${WORK}/missing_only.c" -o "${WORK}/missing_only.o"
ar rcs "${WORK}/libhelper.a" "${WORK}/helper.o"

{
  echo "=== Variant 1: Normal -bundle (no -kext) with undefined symbol ==="
  set +e
  clang -target x86_64-apple-macosx15.0 -isysroot "${SDK}" -bundle "${WORK}/missing_only.o" -o "${WORK}/v1.bundle" 2>&1
  echo "Exit code: $?"

  echo ""
  echo "=== Variant 2: -kext with undefined external symbol ==="
  clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -Xlinker -kext -nostdlib -lkmod \
    "${WORK}/kmod_min.o" "${WORK}/missing_only.o" -o "${WORK}/v2.kextbin" 2>&1
  echo "Exit code: $?"
  otool -hv "${WORK}/v2.kextbin"
  nm -u "${WORK}/v2.kextbin"

  echo ""
  echo "=== Variant 3: -kext with libhelper.a resolving symbol (0 undefined) ==="
  cat > "${WORK}/resolved_only.c" <<'EOF'
extern int resolved_helper(void);
int call_ok(void) { return resolved_helper(); }
EOF
  clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -c "${WORK}/resolved_only.c" -o "${WORK}/resolved_only.o"
  clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -Xlinker -kext -nostdlib -lkmod \
    "${WORK}/kmod_min.o" "${WORK}/resolved_only.o" "${WORK}/libhelper.a" -o "${WORK}/v3.kextbin" 2>&1
  echo "Exit code: $?"
  otool -hv "${WORK}/v3.kextbin"
  echo "nm -u count: $(nm -u "${WORK}/v3.kextbin" | wc -l)"

  echo ""
  echo "=== Variant 4: -kext with mixed resolved (libhelper.a) + external KPI symbol ==="
  clang -target x86_64-apple-macosx15.0 -mkernel -isysroot "${SDK}" -Xlinker -kext -nostdlib -lkmod \
    "${WORK}/kmod_min.o" "${WORK}/main.o" "${WORK}/libhelper.a" -o "${WORK}/v4.kextbin" 2>&1
  echo "Exit code: $?"
  otool -hv "${WORK}/v4.kextbin"
  nm -u "${WORK}/v4.kextbin"
  set -e
} > "${OUT_LOG}"

rm -rf "${WORK}"
