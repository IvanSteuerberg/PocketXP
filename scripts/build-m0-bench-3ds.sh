#!/usr/bin/env bash
#
# PocketXP - Clean-room MIT RGSS1 Runtime for Nintendo 3DS
# Builds the Milestone 0 on-device CRuby correctness suite + micro-benchmarks
# (tests/m0_ruby_benchmark/ruby_bench_3ds.c) into pocketxp_m0_bench.3dsx,
# linked against the static CRuby produced by scripts/build-ruby-3ds.sh.
#
# Usage (inside pocketxp-dev:latest or devkitpro/devkitarm):
#   scripts/build-m0-bench-3ds.sh
# Environment:
#   RUBY_INSTALL_DIR  static CRuby install prefix (default third_party/install-3ds/ruby)
#   BUILD_DIR         output directory (default build-m0-bench)
#
# SPDX-License-Identifier: MIT

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

: "${DEVKITPRO:=/opt/devkitpro}"
: "${DEVKITARM:=${DEVKITPRO}/devkitARM}"
export PATH="${DEVKITARM}/bin:${DEVKITPRO}/tools/bin:${DEVKITPRO}/portlibs/3ds/bin:${PATH}"

RUBY_INSTALL_DIR="${RUBY_INSTALL_DIR:-${REPO_ROOT}/third_party/install-3ds/ruby}"
BUILD_DIR="${BUILD_DIR:-${REPO_ROOT}/build-m0-bench}"
PORTLIBS_3DS="${DEVKITPRO}/portlibs/3ds"
LIBCTRU="${DEVKITPRO}/libctru"
NAME="pocketxp_m0_bench"

LIBS_FILE="${RUBY_INSTALL_DIR}/ruby-3ds-libs.txt"
if [[ ! -f "${LIBS_FILE}" ]]; then
  echo "ERROR: ${LIBS_FILE} not found. Run scripts/build-ruby-3ds.sh first." >&2
  exit 1
fi

ARCH_FLAGS=(-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -D__3DS__)
CFLAGS=(-O2 -g -std=gnu11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections "${ARCH_FLAGS[@]}")

RUBY_HDR_ROOT="$(find "${RUBY_INSTALL_DIR}/include" -maxdepth 1 -type d -name 'ruby-*' | head -n 1)"
if [[ -z "${RUBY_HDR_ROOT}" ]]; then
  echo "ERROR: Could not find ruby-* include directory under ${RUBY_INSTALL_DIR}/include" >&2
  exit 1
fi

INCLUDES=(
  "-isystem${RUBY_HDR_ROOT}"
  "-isystem${RUBY_HDR_ROOT}/arm-eabi"
  "-I${REPO_ROOT}/runtime/platform/3ds"
  "-I${LIBCTRU}/include"
  "-I${PORTLIBS_3DS}/include"
)

mkdir -p "${BUILD_DIR}"

echo "[1/4] Compiling ruby_bench_3ds.c..."
arm-none-eabi-gcc "${CFLAGS[@]}" "${INCLUDES[@]}" \
  -c "${REPO_ROOT}/tests/m0_ruby_benchmark/ruby_bench_3ds.c" \
  -o "${BUILD_DIR}/ruby_bench_3ds.o"

echo "[2/4] Compiling posix_shims.c..."
arm-none-eabi-gcc "${CFLAGS[@]}" "${INCLUDES[@]}" \
  -c "${REPO_ROOT}/runtime/platform/3ds/posix_shims.c" \
  -o "${BUILD_DIR}/posix_shims.o"

RUBY_LINK_ARGS=()
while IFS= read -r line; do
  line="${line%%#*}"
  line="${line#"${line%%[![:space:]]*}"}"
  line="${line%"${line##*[![:space:]]}"}"
  if [[ -n "${line}" ]]; then
    line="${line//\$\{RUBY_INSTALL_DIR\}/${RUBY_INSTALL_DIR}}"
    # shellcheck disable=SC2206
    RUBY_LINK_ARGS+=( ${line} )
  fi
done < "${LIBS_FILE}"

echo "[3/4] Linking ${NAME}.elf..."
arm-none-eabi-gcc \
  "${ARCH_FLAGS[@]}" \
  -specs=3dsx.specs \
  -Wl,--gc-sections \
  -Wl,-Map,"${BUILD_DIR}/${NAME}.map" \
  "${BUILD_DIR}/ruby_bench_3ds.o" \
  "${BUILD_DIR}/posix_shims.o" \
  "${RUBY_LINK_ARGS[@]}" \
  -L"${PORTLIBS_3DS}/lib" \
  -L"${LIBCTRU}/lib" \
  -o "${BUILD_DIR}/${NAME}.elf"

echo "[4/4] Building SMDH and ${NAME}.3dsx..."
smdhtool --create \
  "PocketXP M0 Bench" \
  "CRuby 3.1.6 on-device suite" \
  "PocketXP Contributors" \
  "${LIBCTRU}/default_icon.png" \
  "${BUILD_DIR}/${NAME}.smdh"

3dsxtool \
  "${BUILD_DIR}/${NAME}.elf" \
  "${BUILD_DIR}/${NAME}.3dsx" \
  --smdh="${BUILD_DIR}/${NAME}.smdh"

echo "=== Build Summary ==="
ls -lh "${BUILD_DIR}/${NAME}.elf" "${BUILD_DIR}/${NAME}.3dsx"
arm-none-eabi-size "${BUILD_DIR}/${NAME}.elf"
UNDEF_STRONG="$(arm-none-eabi-nm -u "${BUILD_DIR}/${NAME}.elf" | grep -E '^[[:space:]]*U ' || true)"
if [[ -n "${UNDEF_STRONG}" ]]; then
  echo "ERROR: Strong undefined symbols in ELF:"
  echo "${UNDEF_STRONG}"
  exit 1
fi
ELF_SYMS="$(arm-none-eabi-nm "${BUILD_DIR}/${NAME}.elf")"
if ! grep -qE ' [A-Za-z] __end__$' <<< "${ELF_SYMS}"; then
  echo "WARNING: __end__ not defined; baseline image size will be reported as 0."
fi
echo "PASS: ${BUILD_DIR}/${NAME}.3dsx built with zero strong undefined symbols."
