#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Convenience wrapper around tools/pxp-forwarder/build_forwarder.py for building
# clean-room Nintendo 3DS Home Menu forwarder .cia shortcuts for PocketXP games.
#
# Usage:
#   scripts/build-forwarder-cia.sh --game-path <path> [--title <name>] [--out <file.cia>]
#                                  [--icon <png>] [--banner <png>] [--stub-elf <elf>]
#                                  [--check-only | --dry-run]

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILDER="${REPO_ROOT}/tools/pxp-forwarder/build_forwarder.py"

if [[ $# -eq 1 && ( "$1" == "--check-only" || "$1" == "--dry-run" ) ]]; then
    exec python3 "${BUILDER}" \
        --game-path "sdmc:/3ds/pocketxp/games/sample_game.pxp" \
        --title "Sample RPG" \
        --out "/tmp/sample_game-forwarder.cia" \
        --dry-run
fi

# Auto-locate prebuilt pxp-forwarder.elf if caller did not pass --stub-elf.
HAS_STUB=0
for arg in "$@"; do
    if [[ "$arg" == "--stub-elf" ]]; then
        HAS_STUB=1
        break
    fi
done

EXTRA_ARGS=()
if [[ "${HAS_STUB}" == "0" ]]; then
    for cand in \
        "${REPO_ROOT}/build-3ds-full/tools/pxp-forwarder/pxp-forwarder.elf" \
        "${REPO_ROOT}/build-3ds/tools/pxp-forwarder/pxp-forwarder.elf" \
        "${REPO_ROOT}/build-3ds-full/pxp-forwarder.elf" \
        "${REPO_ROOT}/build-3ds/pxp-forwarder.elf"; do
        if [[ -s "${cand}" ]]; then
            EXTRA_ARGS+=(--stub-elf "${cand}")
            break
        fi
    done
fi

exec python3 "${BUILDER}" "${EXTRA_ARGS[@]}" "$@"
