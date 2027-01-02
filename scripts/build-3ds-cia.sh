#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Packages PocketXP as an SDMC Home Menu .cia archive using makerom + bannertool.
# Usage:
#   scripts/build-3ds-cia.sh [--elf <path>] [--smdh <path>] [--icon <path>]
#                            [--banner <path>] [--audio <path>] [--rsf <path>]
#                            [--out <path>] [--no-auto-assets] [--check-only] [--help]

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEFAULT_BUILD_DIR="${REPO_ROOT}/build-3ds-full"
ASSET_GEN="${REPO_ROOT}/packaging/3ds/generate_assets.py"

ELF=""
SMDH=""
ICON=""
BANNER=""
AUDIO=""
RSF="${REPO_ROOT}/packaging/3ds/pocketxp.rsf"
OUT="${DEFAULT_BUILD_DIR}/pocketxp.cia"
ELF_EXPLICIT=0
SMDH_EXPLICIT=0
AUTO_ASSETS=1
CHECK_ONLY=0

STAGING_DIR=""
cleanup() {
    if [[ -n "${STAGING_DIR}" && -d "${STAGING_DIR}" ]]; then
        rm -rf "${STAGING_DIR}"
    fi
}
trap cleanup EXIT

usage() {
    cat <<'EOF'
Usage: scripts/build-3ds-cia.sh [options]

Package a PocketXP 3DS ELF into an installable SDMC .cia archive.

Options:
  --elf <path>      Input ELF (default: build-3ds-full/pocketxp.elf)
  --smdh <path>     Input SMDH metadata/icon (default: build-3ds-full/pocketxp.smdh;
                    auto-generated via bannertool makesmdh if absent)
  --icon <path>     48x48 PNG icon (auto-generated when building SMDH)
  --banner <path>   256x128 PNG banner image for bannertool makebanner
  --audio <path>    Banner WAV/OGG audio (required together with --banner)
  --rsf <path>      makerom RSF profile (default: packaging/3ds/pocketxp.rsf)
  --out <path>      Output .cia path (default: build-3ds-full/pocketxp.cia)
  --no-auto-assets  Disable clean-room procedural icon/banner/audio generation
  --check-only      Validate RSF profile, procedural asset generator, and inputs
  --help, -h        Show this help and exit

When --banner/--audio are omitted (and --no-auto-assets is not set), clean-room
procedural icon, banner, and chime audio are generated into a temporary staging
directory via packaging/3ds/generate_assets.py.

Requires open-source makerom and bannertool binaries on PATH when building
(preinstalled in docker/Dockerfile.3ds as /usr/local/bin/{makerom,bannertool}).
EOF
}

die() {
    echo "ERROR: $*" >&2
    exit 1
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --elf)
            [[ $# -ge 2 ]] || die "--elf requires a path"
            ELF="$2"
            ELF_EXPLICIT=1
            shift 2
            ;;
        --smdh)
            [[ $# -ge 2 ]] || die "--smdh requires a path"
            SMDH="$2"
            SMDH_EXPLICIT=1
            shift 2
            ;;
        --icon)
            [[ $# -ge 2 ]] || die "--icon requires a path"
            ICON="$2"
            shift 2
            ;;
        --banner)
            [[ $# -ge 2 ]] || die "--banner requires a path"
            BANNER="$2"
            shift 2
            ;;
        --audio)
            [[ $# -ge 2 ]] || die "--audio requires a path"
            AUDIO="$2"
            shift 2
            ;;
        --rsf)
            [[ $# -ge 2 ]] || die "--rsf requires a path"
            RSF="$2"
            shift 2
            ;;
        --out)
            [[ $# -ge 2 ]] || die "--out requires a path"
            OUT="$2"
            shift 2
            ;;
        --no-auto-assets)
            AUTO_ASSETS=0
            shift
            ;;
        --check-only)
            CHECK_ONLY=1
            shift
            ;;
        --help|-h)
            usage
            exit 0
            ;;
        *)
            die "unknown argument: $1 (use --help)"
            ;;
    esac
done

if [[ -z "${ELF}" ]]; then
    ELF="${DEFAULT_BUILD_DIR}/pocketxp.elf"
fi
if [[ -z "${SMDH}" ]]; then
    SMDH="${DEFAULT_BUILD_DIR}/pocketxp.smdh"
fi

# Extracts the first scalar value for a key from the RSF profile.
rsf_value() {
    local rsf="$1"
    local key="$2"
    awk -v k="$key" '
        /^[[:space:]]*#/ { next }
        {
            line = $0
            sub(/^[[:space:]]+/, "", line)
            if (line ~ ("^" k "[[:space:]]*:")) {
                sub("^" k "[[:space:]]*:[[:space:]]*", "", line)
                sub(/[[:space:]]+$/, "", line)
                if (line != "") {
                    print line
                    exit
                }
            }
        }
    ' "$rsf"
}

validate_rsf() {
    local rsf="$1"
    [[ -f "$rsf" ]] || die "RSF profile not found: ${rsf}"
    [[ -s "$rsf" ]] || die "RSF profile is empty: ${rsf}"
    if grep -q $'\r' "$rsf"; then
        die "RSF profile contains CRLF line endings: ${rsf}"
    fi
    if grep -q $'\t' "$rsf"; then
        die "RSF profile contains tab characters: ${rsf}"
    fi

    if ! awk '
        /^[[:space:]]*$/ { next }
        /^[[:space:]]*#/ { next }
        /^[[:space:]]*-[[:space:]]+[^[:space:]]/ { next }
        /^[[:space:]]*[A-Za-z0-9_]+[[:space:]]*:[[:space:]]*$/ { next }
        /^[[:space:]]*[A-Za-z0-9_]+[[:space:]]*:[[:space:]]*[^[:space:]]/ { next }
        {
            printf "invalid RSF line %d: %s\n", NR, $0 > "/dev/stderr"
            bad = 1
        }
        END { exit bad ? 1 : 0 }
    ' "$rsf"; then
        die "RSF syntax validation failed: ${rsf}"
    fi

    local section
    for section in BasicInfo TitleInfo CardInfo Option AccessControlInfo SystemControlInfo; do
        grep -Eq "^${section}:[[:space:]]*$" "$rsf" \
            || die "RSF missing top-level section: ${section}"
    done

    local expected key want raw got
    local -a required_fields=(
        "Title|PocketXP"
        "CompanyCode|00"
        "ProductCode|CTR-P-PXPR"
        "ContentType|Application"
        "UseOnSD|true"
        "UniqueId|0x050C0"
        "CoreVersion|2"
        "EnableL2Cache|true"
        "CanAccessCore2|true"
        "CpuSpeed|804MHz"
        "SystemMode|64MB"
        "SystemModeExt|124MB"
        "IdealProcessor|0"
        "AffinityMask|1"
        "Priority|16"
        "HandleTableSize|0x200"
        "MemoryType|Application"
        "StackSize|0x00200000"
    )
    for expected in "${required_fields[@]}"; do
        key="${expected%%|*}"
        want="${expected#*|}"
        raw="$(rsf_value "$rsf" "$key")"
        got="${raw%\"}"
        got="${got#\"}"
        if [[ -z "${got}" ]]; then
            die "RSF missing required field: ${key}"
        fi
        if [[ "${got}" != "${want}" ]]; then
            die "RSF field ${key}='${got}' (expected '${want}')"
        fi
    done

    local svc
    local -a required_services=(
        "apt:U" "cfg:u" "dsp::DSP" "fs:USER" "gsp::Gpu" "hid:USER"
        "http:C" "ndm:u" "ptm:u" "ac:u" "am:net" "soc:U"
    )
    for svc in "${required_services[@]}"; do
        grep -Eq "^[[:space:]]*-[[:space:]]+\"?${svc}\"?[[:space:]]*$" "$rsf" \
            || die "RSF missing ServiceAccessControl entry: ${svc}"
    done
    grep -Eq '^[[:space:]]*-[[:space:]]+"?DirectSdmc"?[[:space:]]*$' "$rsf" \
        || die "RSF missing FileSystemAccess entry: DirectSdmc"
    grep -Eq '^[[:space:]]*SystemCallAccess:[[:space:]]*$' "$rsf" \
        || die "RSF missing AccessControlInfo/SystemCallAccess section"

    raw="$(rsf_value "$rsf" "Logo")"
    got="${raw%\"}"
    got="${got#\"}"
    if [[ -n "${got}" && "${got}" != "Homebrew" ]]; then
        die "RSF field Logo='${got}' (expected 'Homebrew')"
    fi
}

echo "==> Validating RSF profile: ${RSF}"
validate_rsf "${RSF}"

if [[ -n "${BANNER}" && -z "${AUDIO}" ]]; then
    die "--banner requires --audio"
fi
if [[ -z "${BANNER}" && -n "${AUDIO}" ]]; then
    die "--audio requires --banner"
fi
if [[ -n "${ICON}" && ! -s "${ICON}" ]]; then
    die "missing or empty icon image: ${ICON}"
fi
if [[ -n "${BANNER}" && ! -s "${BANNER}" ]]; then
    die "missing or empty banner image: ${BANNER}"
fi
if [[ -n "${AUDIO}" && ! -s "${AUDIO}" ]]; then
    die "missing or empty banner audio: ${AUDIO}"
fi

if [[ -s "${ELF}" ]]; then
    echo "==> ELF input: ${ELF}"
elif [[ "${ELF_EXPLICIT}" == "1" ]]; then
    die "missing or empty ELF: ${ELF}"
elif [[ "${CHECK_ONLY}" == "1" ]]; then
    echo "    note: default ELF not built yet: ${ELF}"
else
    die "missing or empty ELF: ${ELF} (build it first with scripts/build-3ds-full.sh)"
fi

if [[ -s "${SMDH}" ]]; then
    echo "==> SMDH input: ${SMDH}"
elif [[ "${SMDH_EXPLICIT}" == "1" ]]; then
    die "missing or empty SMDH: ${SMDH}"
elif [[ "${CHECK_ONLY}" == "1" ]]; then
    echo "    note: default SMDH not built yet: ${SMDH} (auto-generated on build if needed)"
fi

MAKEROM="$(command -v makerom || true)"
BANNERTOOL="$(command -v bannertool || true)"
PYTHON3="$(command -v python3 || true)"

if [[ "${AUTO_ASSETS}" == "1" ]]; then
    [[ -f "${ASSET_GEN}" ]] || die "procedural asset generator missing: ${ASSET_GEN}"
    [[ -n "${PYTHON3}" ]] || die "python3 is required for procedural 3DS asset generation"
    STAGING_DIR="$(mktemp -d)"
    echo "==> Generating & verifying clean-room procedural 3DS assets..."
    "${PYTHON3}" "${ASSET_GEN}" --out-dir "${STAGING_DIR}" --check
    if [[ -z "${ICON}" ]]; then
        ICON="${STAGING_DIR}/icon.png"
    fi
    if [[ -z "${BANNER}" && -z "${AUDIO}" ]]; then
        BANNER="${STAGING_DIR}/banner.png"
        AUDIO="${STAGING_DIR}/banner.wav"
    fi
fi

if [[ "${CHECK_ONLY}" == "1" ]]; then
    if [[ -n "${MAKEROM}" ]]; then
        echo "==> makerom: ${MAKEROM}"
    else
        echo "    note: makerom not found on PATH (not required for --check-only)"
    fi
    if [[ -n "${BANNERTOOL}" ]]; then
        echo "==> bannertool: ${BANNERTOOL}"
        if [[ -n "${BANNER}" && -n "${AUDIO}" ]]; then
            check_bnr="${STAGING_DIR}/check.bnr"
            "${BANNERTOOL}" makebanner -i "${BANNER}" -a "${AUDIO}" -o "${check_bnr}"
            [[ -s "${check_bnr}" ]] || die "bannertool makebanner check produced empty output"
            echo "==> bannertool makebanner self-test passed ($(wc -c < "${check_bnr}" | tr -d '[:space:]') bytes)"
        fi
        if [[ -n "${ICON}" ]]; then
            check_smdh="${STAGING_DIR}/check.smdh"
            "${BANNERTOOL}" makesmdh \
                -s "PocketXP" \
                -l "PocketXP Open-Source RGSS1 Runtime" \
                -p "PocketXP Contributors" \
                -i "${ICON}" \
                -o "${check_smdh}"
            [[ -s "${check_smdh}" ]] || die "bannertool makesmdh check produced empty output"
            echo "==> bannertool makesmdh self-test passed ($(wc -c < "${check_smdh}" | tr -d '[:space:]') bytes)"
        fi
    else
        echo "    note: bannertool not found on PATH (not required for --check-only)"
    fi
    echo "==> RSF validation passed: ${RSF}"
    echo "==> CIA packaging check OK (output would be: ${OUT})"
    exit 0
fi

if [[ -z "${MAKEROM}" || -z "${BANNERTOOL}" ]]; then
    {
        echo "ERROR: required 3DS packaging tool(s) not found on PATH:"
        if [[ -z "${MAKEROM}" ]]; then
            echo "  - makerom (MIT: https://github.com/3DSGuy/Project_CTR)"
        fi
        if [[ -z "${BANNERTOOL}" ]]; then
            echo "  - bannertool (MIT: https://github.com/carstene1ns/3ds-bannertool)"
        fi
        echo ""
        echo "Either run inside the pocketxp-dev:latest container built from"
        echo "docker/Dockerfile.3ds, or install makerom + bannertool onto PATH:"
        echo ""
        echo "    export PATH=\"\$HOME/tools/3ds:\$PATH\""
        echo ""
        echo "Then verify with: scripts/build-3ds-cia.sh --check-only"
    } >&2
    exit 1
fi

mkdir -p "$(dirname "${OUT}")"

if [[ ! -s "${SMDH}" ]]; then
    if [[ -z "${ICON}" ]]; then
        die "missing SMDH (${SMDH}) and no icon available to generate one"
    fi
    SMDH="${OUT%.cia}.smdh"
    echo "==> Generating SMDH icon: ${SMDH}"
    "${BANNERTOOL}" makesmdh \
        -s "PocketXP" \
        -l "PocketXP Open-Source RGSS1 Runtime" \
        -p "PocketXP Contributors" \
        -i "${ICON}" \
        -o "${SMDH}"
fi

BANNER_BIN=""
if [[ -n "${BANNER}" && -n "${AUDIO}" ]]; then
    BANNER_BIN="${OUT%.cia}.bnr"
    echo "==> Building banner: ${BANNER_BIN}"
    "${BANNERTOOL}" makebanner -i "${BANNER}" -a "${AUDIO}" -o "${BANNER_BIN}"
else
    fallback_bnr="${OUT%.cia}.bnr"
    if [[ -s "${fallback_bnr}" ]]; then
        BANNER_BIN="${fallback_bnr}"
        echo "==> Using prebuilt banner: ${BANNER_BIN}"
    else
        echo "    note: no --banner/--audio supplied; invoking makerom without -banner"
    fi
fi

makerom_args=(-f cia -o "${OUT}" -rsf "${RSF}" -elf "${ELF}" -exefslogo -icon "${SMDH}")
if [[ -n "${BANNER_BIN}" ]]; then
    makerom_args+=(-banner "${BANNER_BIN}")
fi

echo "==> Running makerom..."
"${MAKEROM}" "${makerom_args[@]}"

if [[ ! -s "${OUT}" ]]; then
    die "makerom did not produce output: ${OUT}"
fi

# Verify standard CTR CIA archive header size (0x2020 little-endian at offset 0).
if [[ -n "${PYTHON3}" ]]; then
    "${PYTHON3}" - "${OUT}" <<'PY'
import struct, sys
path = sys.argv[1]
with open(path, "rb") as f:
    hdr = f.read(32)
if len(hdr) < 32:
    raise SystemExit(f"ERROR: CIA file too small ({len(hdr)} bytes): {path}")
hdr_size, cia_type, cia_ver = struct.unpack_from("<IHH", hdr, 0)
if hdr_size != 0x2020:
    raise SystemExit(f"ERROR: unexpected CIA header size 0x{hdr_size:x} (expected 0x2020): {path}")
PY
fi

size_bytes="$(wc -c < "${OUT}" | tr -d '[:space:]')"
size_kib=$(( (size_bytes + 1023) / 1024 ))
echo "==> Built valid CIA: ${OUT} (${size_bytes} bytes, ${size_kib} KiB)"
