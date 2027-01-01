#!/usr/bin/env bash
#
# PocketXP - Clean-room MIT RGSS1 Runtime for Nintendo 3DS
# Standalone link verification test: compiles ruby_link_smoke.c + posix_shims.c
# and links against third_party/install-3ds/ruby/ to produce a real .elf and .3dsx
# with zero undefined symbols.
#
# SPDX-License-Identifier: MIT

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

: "${DEVKITPRO:=/opt/devkitpro}"
: "${DEVKITARM:=${DEVKITPRO}/devkitARM}"
export PATH="${DEVKITARM}/bin:${DEVKITPRO}/tools/bin:${DEVKITPRO}/portlibs/3ds/bin:${PATH}"

RUBY_INSTALL_DIR="${RUBY_INSTALL_DIR:-${REPO_ROOT}/third_party/install-3ds/ruby}"
BUILD_DIR="${BUILD_DIR:-${REPO_ROOT}/build-ruby-link-test}"
PORTLIBS_3DS="${DEVKITPRO}/portlibs/3ds"
LIBCTRU="${DEVKITPRO}/libctru"

LIBS_FILE="${RUBY_INSTALL_DIR}/ruby-3ds-libs.txt"
if [[ ! -f "${LIBS_FILE}" ]]; then
  echo "ERROR: ${LIBS_FILE} not found. Run scripts/build-ruby-3ds.sh first." >&2
  exit 1
fi

ARCH_FLAGS=(-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -D__3DS__)
CFLAGS=(-O2 -g -std=gnu11 -Wall -Wextra -ffunction-sections -fdata-sections "${ARCH_FLAGS[@]}")

# Discover installed Ruby header directories (config.h lives under include/ruby-3.1.0/arm-eabi).
RUBY_HDR_ROOT="$(find "${RUBY_INSTALL_DIR}/include" -maxdepth 1 -type d -name 'ruby-*' | head -n 1)"
if [[ -z "${RUBY_HDR_ROOT}" ]]; then
  echo "ERROR: Could not find ruby-* include directory under ${RUBY_INSTALL_DIR}/include" >&2
  exit 1
fi
RUBY_ARCH_HDR="${RUBY_HDR_ROOT}/arm-eabi"

INCLUDES=(
  "-I${RUBY_HDR_ROOT}"
  "-I${RUBY_ARCH_HDR}"
  "-I${REPO_ROOT}/runtime/platform/3ds"
  "-I${LIBCTRU}/include"
  "-I${PORTLIBS_3DS}/include"
)

mkdir -p "${BUILD_DIR}"

echo "[1/4] Compiling ruby_link_smoke.c..."
arm-none-eabi-gcc "${CFLAGS[@]}" -Wno-unused-parameter "${INCLUDES[@]}" \
  -c "${REPO_ROOT}/tests/m0_ruby_link_test/ruby_link_smoke.c" \
  -o "${BUILD_DIR}/ruby_link_smoke.o"

echo "[2/4] Compiling posix_shims.c..."
arm-none-eabi-gcc "${CFLAGS[@]}" -Werror "${INCLUDES[@]}" \
  -c "${REPO_ROOT}/runtime/platform/3ds/posix_shims.c" \
  -o "${BUILD_DIR}/posix_shims.o"

# Read link specification written by build-ruby-3ds.sh (comments and blanks ignored).
RUBY_LINK_ARGS=()
while IFS= read -r line; do
  line="${line%%#*}"
  line="${line#"${line%%[![:space:]]*}"}"
  line="${line%"${line##*[![:space:]]}"}"
  if [[ -n "${line}" ]]; then
    # Expand ${RUBY_INSTALL_DIR} if present.
    line="${line//\$\{RUBY_INSTALL_DIR\}/${RUBY_INSTALL_DIR}}"
    # shellcheck disable=SC2206
    RUBY_LINK_ARGS+=( ${line} )
  fi
done < "${LIBS_FILE}"

echo "[3/4] Linking ruby_link_smoke.elf..."
arm-none-eabi-gcc \
  "${ARCH_FLAGS[@]}" \
  -specs=3dsx.specs \
  -Wl,--gc-sections \
  -Wl,-Map,"${BUILD_DIR}/ruby_link_smoke.map" \
  "${BUILD_DIR}/ruby_link_smoke.o" \
  "${BUILD_DIR}/posix_shims.o" \
  "${RUBY_LINK_ARGS[@]}" \
  -L"${PORTLIBS_3DS}/lib" \
  -L"${LIBCTRU}/lib" \
  -o "${BUILD_DIR}/ruby_link_smoke.elf"

echo "[4/4] Building SMDH and ruby_link_smoke.3dsx..."
smdhtool --create \
  "PocketXP Ruby Smoke" \
  "M0 CRuby 3.1.6 Static Link Test" \
  "PocketXP Contributors" \
  "${LIBCTRU}/default_icon.png" \
  "${BUILD_DIR}/ruby_link_smoke.smdh"

3dsxtool \
  "${BUILD_DIR}/ruby_link_smoke.elf" \
  "${BUILD_DIR}/ruby_link_smoke.3dsx" \
  --smdh="${BUILD_DIR}/ruby_link_smoke.smdh"

echo "=== Verification Summary ==="
ls -lh "${BUILD_DIR}/ruby_link_smoke.elf" "${BUILD_DIR}/ruby_link_smoke.3dsx"
arm-none-eabi-size "${BUILD_DIR}/ruby_link_smoke.elf"
UNDEF_STRONG="$(arm-none-eabi-nm -u "${BUILD_DIR}/ruby_link_smoke.elf" | grep -E '^[[:space:]]*U ' || true)"
UNDEF_WEAK_COUNT="$(arm-none-eabi-nm -u "${BUILD_DIR}/ruby_link_smoke.elf" | grep -cE '^[[:space:]]*w ' || true)"
if [[ -n "${UNDEF_STRONG}" ]]; then
  echo "ERROR: Strong undefined symbols in ELF:"
  echo "${UNDEF_STRONG}"
  exit 1
fi
echo "PASS: Zero strong undefined symbols (${UNDEF_WEAK_COUNT} standard weak runtime hooks)."
CORO_DISASM="$(arm-none-eabi-objdump -d --disassemble=coroutine_transfer "${BUILD_DIR}/ruby_link_smoke.elf")"
echo "=== coroutine_transfer ==="
echo "${CORO_DISASM}"
if ! echo "${CORO_DISASM}" | grep -qE 'vpush.*d8-d15|fstmfdd.*d8-d15|vstmdb.*d8-d15|fstmd.*d8-d15'; then
  echo "ERROR: coroutine_transfer does not save VFP callee-saved registers d8-d15!"
  exit 1
fi
if ! echo "${CORO_DISASM}" | grep -qE 'vpop.*d8-d15|fldmfdd.*d8-d15|vldmia.*d8-d15|fldmd.*d8-d15'; then
  echo "ERROR: coroutine_transfer does not restore VFP callee-saved registers d8-d15!"
  exit 1
fi
echo "PASS: coroutine_transfer preserves VFP d8-d15 (hard-float AAPCS-VFP)."
if ! arm-none-eabi-readelf -A "${BUILD_DIR}/ruby_link_smoke.elf" | grep -q 'Tag_ABI_VFP_args: VFP registers'; then
  echo "ERROR: ELF is missing hard-float VFP ABI tag!"
  exit 1
fi
echo "PASS: ELF ABI is ARMv6K VFP hard-float."
