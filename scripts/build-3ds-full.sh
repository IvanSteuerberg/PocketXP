#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Builds PocketXP Nintendo 3DS (.3dsx) inside pocketxp-dev:latest.
# Usage:
#   scripts/build-3ds-full.sh [--ruby-dir /path/to/install-3ds/ruby] [--build-dir /tmp/build-3ds-full] [--out /path/to/pocketxp_full_3ds.3dsx] [--jobs N] [--check-ci]

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RUBY_DIR="${REPO_ROOT}/third_party/install-3ds/ruby"
BUILD_DIR="${REPO_ROOT}/build-3ds-full"
CI_BUILD_DIR="${REPO_ROOT}/build-3ds-ci"
OUT_3DSX=""
JOBS="$(nproc)"
CHECK_CI=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --ruby-dir)
            RUBY_DIR="$2"
            shift 2
            ;;
        --build-dir)
            BUILD_DIR="$2"
            shift 2
            ;;
        --ci-build-dir)
            CI_BUILD_DIR="$2"
            shift 2
            ;;
        --out)
            OUT_3DSX="$2"
            shift 2
            ;;
        --jobs|-j)
            if [[ $# -lt 2 ]] || ! [[ "$2" =~ ^[1-9][0-9]*$ ]]; then
                echo "ERROR: $1 requires a positive integer job count" >&2
                exit 2
            fi
            JOBS="$2"
            shift 2
            ;;
        --check-ci)
            CHECK_CI=1
            shift
            ;;
        *)
            echo "Unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [[ ! -f "${RUBY_DIR}/lib/libruby-static.a" ]]; then
    echo "ERROR: missing ${RUBY_DIR}/lib/libruby-static.a" >&2
    exit 1
fi

echo "==> Configuring full 3DS build (POCKETXP_ENABLE_3DS_RUBY=ON)"
cmake -S "${REPO_ROOT}" -B "${BUILD_DIR}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake \
    -DPOCKETXP_TARGET=3ds \
    -DPOCKETXP_ENABLE_3DS_RUBY=ON \
    -DPOCKETXP_3DS_RUBY_DIR="${RUBY_DIR}" \
    -DCMAKE_BUILD_TYPE=Release

echo "==> Building full 3DS target (-j${JOBS})"
cmake --build "${BUILD_DIR}" -j"${JOBS}"

ls -lh "${BUILD_DIR}/pocketxp.elf" "${BUILD_DIR}/pocketxp.3dsx" "${BUILD_DIR}/pocketxp.smdh"

if [[ -n "${OUT_3DSX}" ]]; then
    mkdir -p "$(dirname "${OUT_3DSX}")"
    cp "${BUILD_DIR}/pocketxp.3dsx" "${OUT_3DSX}"
    echo "==> Copied ${OUT_3DSX}"
fi

if [[ "${CHECK_CI}" -eq 1 ]]; then
    echo "==> Configuring CI-mode 3DS build (POCKETXP_ENABLE_3DS_RUBY=OFF)"
    cmake -S "${REPO_ROOT}" -B "${CI_BUILD_DIR}" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake \
        -DPOCKETXP_TARGET=3ds \
        -DPOCKETXP_ENABLE_3DS_RUBY=OFF \
        -DCMAKE_BUILD_TYPE=Release

    echo "==> Building CI-mode 3DS target (-j${JOBS})"
    cmake --build "${CI_BUILD_DIR}" -j"${JOBS}"
    ls -lh "${CI_BUILD_DIR}/pocketxp.elf" "${CI_BUILD_DIR}/pocketxp.3dsx"
fi
