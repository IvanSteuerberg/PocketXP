#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds and runs the PocketXP host CTest suite under AddressSanitizer + UndefinedBehaviorSanitizer.
# Pure C++ suites run with full LeakSanitizer (detect_leaks=1); embedded CRuby suites run with
# detect_leaks=0 because CRuby retains intentional process-lifetime VM globals after ruby_cleanup().

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-${ROOT_DIR}/build-asan}"

echo "==> Configuring ASan + UBSan host build in ${BUILD_DIR}..."
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -G Ninja \
  -DPOCKETXP_TARGET=host \
  -DBUILD_TESTING=ON \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"

echo "==> Building all host targets under ASan + UBSan..."
cmake --build "${BUILD_DIR}"

echo "==> Running pure C++ CTest suites (ASan + LSan + UBSan strict)..."
UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
ASAN_OPTIONS="detect_leaks=1:halt_on_error=1" \
ctest --test-dir "${BUILD_DIR}" --output-on-failure \
  -E "pocketxp_ruby_rgss_e2e|pocketxp_host_cli_smoke|pocketxp_pxp_pack_gui"

echo "==> Running embedded CRuby & Python GUI CTest suites (ASan + UBSan, CRuby global leak suppression)..."
UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
ASAN_OPTIONS="detect_leaks=0:halt_on_error=1" \
ctest --test-dir "${BUILD_DIR}" --output-on-failure \
  -R "pocketxp_ruby_rgss_e2e|pocketxp_host_cli_smoke|pocketxp_pxp_pack_gui"

echo "==> ASan + UBSan audit PASSED!"
