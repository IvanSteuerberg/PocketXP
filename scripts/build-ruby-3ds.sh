#!/usr/bin/env bash
#
# PocketXP - Clean-room MIT RGSS1 Runtime for Nintendo 3DS
# Reproducible cross-build script for statically linked CRuby 3.1.6 (libruby-static.a)
# targeting devkitARM (arm-none-eabi / ARMv6K / VFPv2 hard-float / libctru / newlib).
#
# Intended to run inside devkitpro/devkitarm:latest or pocketxp-dev:latest.
#
# SPDX-License-Identifier: MIT

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

RUBY_VERSION="3.1.6"
RUBY_TARBALL_NAME="ruby-${RUBY_VERSION}.tar.gz"
RUBY_URL="https://cache.ruby-lang.org/pub/ruby/3.1/${RUBY_TARBALL_NAME}"
RUBY_SHA256="0d0dafb859e76763432571a3109d1537d976266be3083445651dc68deed25c22"

RUBY_SRC_CACHE="${REPO_ROOT}/third_party/ruby-src"
PATCH_DIR="${REPO_ROOT}/third_party/patches/ruby-${RUBY_VERSION}"
INSTALL_DIR="${RUBY_INSTALL_DIR:-${REPO_ROOT}/third_party/install-3ds/ruby}"
BUILD_ROOT="${RUBY_BUILD_ROOT:-/tmp/pocketxp-ruby-${RUBY_VERSION}-3ds}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

STATIC_EXTS="${RUBY_STATIC_EXTS:-zlib,stringio,strscan,digest,digest/md5,digest/sha1,digest/sha2,json,json/generator,json/parser,date}"
COROUTINE_BACKEND="${RUBY_COROUTINE:-arm32}"

: "${DEVKITPRO:=/opt/devkitpro}"
: "${DEVKITARM:=${DEVKITPRO}/devkitARM}"
PORTLIBS_3DS="${DEVKITPRO}/portlibs/3ds"
LIBCTRU="${DEVKITPRO}/libctru"
export PATH="${DEVKITARM}/bin:${DEVKITPRO}/tools/bin:${PORTLIBS_3DS}/bin:${PATH}"

ensure_host_deps() {
  local missing=()
  command -v gcc >/dev/null 2>&1 || missing+=(build-essential)
  command -v g++ >/dev/null 2>&1 || missing+=(build-essential)
  command -v make >/dev/null 2>&1 || missing+=(make)
  command -v autoconf >/dev/null 2>&1 || missing+=(autoconf)
  command -v automake >/dev/null 2>&1 || missing+=(automake)
  command -v bison >/dev/null 2>&1 || missing+=(bison)
  command -v ruby >/dev/null 2>&1 || missing+=(ruby)
  command -v curl >/dev/null 2>&1 || missing+=(curl)
  command -v patch >/dev/null 2>&1 || missing+=(patch)
  command -v pkg-config >/dev/null 2>&1 || missing+=(pkg-config)
  if [[ ! -f /usr/include/zlib.h ]]; then
    missing+=(zlib1g-dev)
  fi

  if [[ ${#missing[@]} -gt 0 ]]; then
    echo "Installing missing host build tools: ${missing[*]}"
    apt-get update
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ca-certificates "${missing[@]}"
  fi

  if [[ ! -f "${PORTLIBS_3DS}/lib/libz.a" || ! -f "${PORTLIBS_3DS}/include/zlib.h" ]]; then
    echo "Installing missing 3DS portlib: 3ds-zlib"
    dkp-pacman -Syu --noconfirm 3ds-zlib
  fi
}

download_and_verify_ruby() {
  mkdir -p "${RUBY_SRC_CACHE}"
  local tarball="${RUBY_SRC_CACHE}/${RUBY_TARBALL_NAME}"
  if [[ ! -f "${tarball}" ]]; then
    echo "Downloading ${RUBY_URL}..."
    curl -fSL --retry 3 -o "${tarball}.part" "${RUBY_URL}"
    mv "${tarball}.part" "${tarball}"
  fi
  echo "Verifying SHA256 for ${tarball}..."
  echo "${RUBY_SHA256}  ${tarball}" | sha256sum -c -
}

prepare_source() {
  echo "Preparing clean Ruby ${RUBY_VERSION} build tree in ${BUILD_ROOT}..."
  rm -rf "${BUILD_ROOT}"
  mkdir -p "${BUILD_ROOT}/build"
  tar -xzf "${RUBY_SRC_CACHE}/${RUBY_TARBALL_NAME}" -C "${BUILD_ROOT}"

  local srcdir="${BUILD_ROOT}/ruby-${RUBY_VERSION}"
  if [[ -d "${PATCH_DIR}" ]]; then
    shopt -s nullglob
    local patches=("${PATCH_DIR}"/*.patch)
    shopt -u nullglob
    for p in "${patches[@]}"; do
      echo "Applying patch: $(basename "${p}")"
      (cd "${srcdir}" && patch -p1 -F0 < "${p}")
    done
  fi
}

configure_ruby() {
  local srcdir="${BUILD_ROOT}/ruby-${RUBY_VERSION}"
  local blddir="${BUILD_ROOT}/build"
  local baseruby
  baseruby="$(command -v ruby)"

  echo "Configuring Ruby ${RUBY_VERSION} for arm-none-eabi (3DS ARMv6K hard-float, coroutine=${COROUTINE_BACKEND})..."
  cd "${blddir}"

  CC=arm-none-eabi-gcc \
  CXX=arm-none-eabi-g++ \
  AR=arm-none-eabi-ar \
  RANLIB=arm-none-eabi-ranlib \
  STRIP=arm-none-eabi-strip \
  NM=arm-none-eabi-nm \
  OBJDUMP=arm-none-eabi-objdump \
  CPPFLAGS="-I${LIBCTRU}/include -I${PORTLIBS_3DS}/include" \
  CFLAGS="-O2 -g -std=gnu11 -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -D__3DS__ -DTRANSIENT_HEAP_TOTAL_SIZE=4194304 -ffunction-sections -fdata-sections" \
  ASFLAGS="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -D__3DS__" \
  LDFLAGS="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -specs=3dsx.specs -L${LIBCTRU}/lib -L${PORTLIBS_3DS}/lib" \
  LIBS="-lctru -lm" \
  optflags="-O2 -fno-fast-math" \
  debugflags="-g" \
  "${srcdir}/configure" \
    --build="$("${srcdir}/tool/config.guess")" \
    --host=arm-none-eabi \
    --prefix="${INSTALL_DIR}" \
    --with-baseruby="${baseruby}" \
    --disable-shared \
    --enable-static \
    --with-static-linked-ext \
    --with-ext="${STATIC_EXTS}" \
    --with-zlib-dir="${PORTLIBS_3DS}" \
    --with-coroutine="${COROUTINE_BACKEND}" \
    --disable-install-doc \
    --disable-install-rdoc \
    --disable-install-capi \
    --disable-jit-support \
    --disable-yjit \
    --disable-mjit-support \
    --disable-dln \
    --without-gmp \
    --without-valgrind \
    --disable-rubygems \
    --disable-rpath \
    rb_cv_stack_grow_dir=-1 \
    ac_cv_header_elf_h=no \
    ac_cv_header_sys_mman_h=no \
    ac_cv_header_termios_h=no \
    ac_cv_func_fork=no \
    ac_cv_func_vfork=no \
    ac_cv_func_fork_works=no \
    ac_cv_func_vfork_works=no \
    ac_cv_func_pipe=no \
    ac_cv_func_pipe2=no \
    ac_cv_func_socketpair=no \
    ac_cv_func_waitpid=yes \
    ac_cv_func_wait4=no \
    ac_cv_func_sigaction=no \
    ac_cv_func_sigprocmask=no \
    ac_cv_func_kill=no \
    ac_cv_func_killpg=no \
    ac_cv_func_getuid=no \
    ac_cv_func_geteuid=no \
    ac_cv_func_getgid=no \
    ac_cv_func_getegid=no \
    ac_cv_func_setuid=no \
    ac_cv_func_setgid=no \
    ac_cv_func_seteuid=no \
    ac_cv_func_setegid=no \
    ac_cv_func_getpwuid=no \
    ac_cv_func_getpwnam=no \
    ac_cv_func_umask=no \
    ac_cv_func_chown=no \
    ac_cv_func_lchown=no \
    ac_cv_func_fchown=no \
    ac_cv_func_flock=no \
    ac_cv_func_dlopen=no \
    ac_cv_func_mmap=no \
    ac_cv_func_mprotect=no \
    ac_cv_func_dup3=no \
    ac_cv_func_execv=no \
    ac_cv_func_posix_spawn=no \
    ac_cv_func_getrlimit=no \
    ac_cv_func_setrlimit=no \
    ac_cv_func_getrusage=no \
    ac_cv_func_pthread_kill=no \
    ac_cv_func_pthread_getattr_np=no \
    ac_cv_func_pthread_attr_getguardsize=no \
    ac_cv_func_pthread_sigmask=no \
    ac_cv_func_eventfd=no \
    ac_cv_func_chroot=no \
    ac_cv_func_mkfifo=no \
    ac_cv_func_setsid=no \
    ac_cv_func_setpgid=no \
    ac_cv_func_getpgid=no \
    ac_cv_func_tcgetattr=no \
    ac_cv_func_tcsetattr=no \
    ac_cv_func_ioctl=no \
    ac_cv_func_pread=no \
    ac_cv_func_pwrite=no \
    ac_cv_func_getrandom=no \
    ac_cv_func_setitimer=no \
    ac_cv_func_alarm=no \
    ac_cv_func_pause=no \
    ac_cv_func_sigaltstack=no \
    ac_cv_func_getcontext=no \
    ac_cv_func_setcontext=no \
    ac_cv_func_makecontext=no \
    ac_cv_func_swapcontext=no \
    ac_cv_func_backtrace=no \
    ac_cv_func_sched_yield=no \
    ac_cv_func_sched_getaffinity=no \
    ac_cv_func_getpgrp_void=yes \
    ac_cv_func_setpgrp_void=yes \
    ac_cv_func_memalign=yes \
    ac_cv_func_posix_memalign=no \
    ac_cv_func_clock_gettime=yes \
    ac_cv_func_nanosleep=yes \
    ac_cv_func_getentropy=yes \
    ac_cv_func_sysconf=yes \
    ac_cv_func_link=no \
    ac_cv_func_symlink=yes \
    ac_cv_func_readlink=yes \
    ac_cv_func_statvfs=yes \
    ac_cv_func_utime=yes \
    ac_cv_func_utimes=yes \
    ac_cv_func_ftruncate=yes \
    ac_cv_func_truncate=yes \
    ac_cv_func_fsync=yes \
    ac_cv_func_fdatasync=no \
    ac_cv_func_dup=yes \
    ac_cv_func_dup2=yes \
    ac_cv_func_fcntl=no \
    ac_cv_func_poll=yes \
    ac_cv_func_select=yes \
    ac_cv_func_strlcpy=yes \
    ac_cv_func_strlcat=yes \
    ac_cv_func_explicit_bzero=yes \
    ac_cv_func_qsort_r=yes \
    ac_cv_func_gmtime_r=yes \
    ac_cv_func_localtime_r=yes \
    ac_cv_func_setenv=yes \
    ac_cv_func_unsetenv=yes \
    ac_cv_func_arc4random_buf=yes \
    ac_cv_func_mktime=yes
}

build_and_install() {
  local srcdir="${BUILD_ROOT}/ruby-${RUBY_VERSION}"
  local blddir="${BUILD_ROOT}/build"
  cd "${blddir}"

  echo "Building libruby-static.a and libencs (-j${JOBS})..."
  make -j"${JOBS}" libruby-static.a libencs

  echo "Generating exts.mk and building static extension archives..."
  make -j"${JOBS}" exts.mk
  local ext_static_targets=()
  while IFS= read -r tgt; do
    ext_static_targets+=("${tgt}")
  done < <(grep -oE '^ext/[a-zA-Z0-9_/-]+/static:' exts.mk | sed 's/:$//' | sort -u)
  if [[ ${#ext_static_targets[@]} -eq 0 ]]; then
    echo "ERROR: No static extension targets found in exts.mk" >&2
    exit 1
  fi
  echo "Static extension targets: ${ext_static_targets[*]}"
  make -j"${JOBS}" -f exts.mk "${ext_static_targets[@]}" ext/extinit.o
  make -f enc.mk enc/encinit.o

  echo "Installing headers and static archives into ${INSTALL_DIR}..."
  rm -rf "${INSTALL_DIR}"
  mkdir -p "${INSTALL_DIR}/lib/ruby-static" "${INSTALL_DIR}/include"

  # Install public headers + generated arch config.h
  local api_ver
  api_ver="$(sed -n 's/^RUBY_PROGRAM_VERSION *= *"\([0-9]*\.[0-9]*\)\..*/\1.0/p' "${blddir}/Makefile" | head -n 1 || true)"
  if [[ -z "${api_ver}" ]]; then
    api_ver="3.1.0"
  fi
  local hdr_dst="${INSTALL_DIR}/include/ruby-${api_ver}"
  mkdir -p "${hdr_dst}/arm-eabi"
  cp -a "${srcdir}/include/." "${hdr_dst}/"
  cp -a "${blddir}/.ext/include/arm-eabi/." "${hdr_dst}/arm-eabi/"

  # Install core static library + enc/ext init objects and archives
  cp -f "${blddir}/libruby-static.a" "${INSTALL_DIR}/lib/"
  cp -f "${blddir}/enc/encinit.o" "${INSTALL_DIR}/lib/ruby-static/"
  cp -f "${blddir}/enc/libenc.a" "${INSTALL_DIR}/lib/ruby-static/"
  cp -f "${blddir}/enc/libtrans.a" "${INSTALL_DIR}/lib/ruby-static/"
  cp -f "${blddir}/ext/extinit.o" "${INSTALL_DIR}/lib/ruby-static/"

  local ext_entries=()
  while IFS= read -r archive; do
    local rel="${archive#${blddir}/ext/}"
    local flat="${rel//\//_}"
    cp -f "${archive}" "${INSTALL_DIR}/lib/ruby-static/ext_${flat}"
    ext_entries+=("\${RUBY_INSTALL_DIR}/lib/ruby-static/ext_${flat}")
  done < <(find "${blddir}/ext" -name '*.a' | sort)

  # Record exact link order and flags for downstream CMake / smoke tests.
  {
    echo "# PocketXP CRuby ${RUBY_VERSION} static link specification for Nintendo 3DS"
    echo "# Coroutine backend: ${COROUTINE_BACKEND}"
    echo "# Built extensions (${#ext_entries[@]} archives):"
    cat "${blddir}/ext/extinit.c" | sed 's/^/#   /'
    echo ""
    echo "\${RUBY_INSTALL_DIR}/lib/ruby-static/extinit.o"
    echo "\${RUBY_INSTALL_DIR}/lib/ruby-static/encinit.o"
    echo "-Wl,--start-group"
    for entry in "${ext_entries[@]}"; do
      echo "${entry}"
    done
    echo "\${RUBY_INSTALL_DIR}/lib/ruby-static/libenc.a"
    echo "\${RUBY_INSTALL_DIR}/lib/ruby-static/libtrans.a"
    echo "\${RUBY_INSTALL_DIR}/lib/libruby-static.a"
    echo "-lz"
    echo "-lctru"
    echo "-lm"
    echo "-Wl,--end-group"
  } > "${INSTALL_DIR}/ruby-3ds-libs.txt"

  # Also save generated extinit.c / encinit.c for inspection.
  cp -f "${blddir}/ext/extinit.c" "${INSTALL_DIR}/lib/ruby-static/extinit.c"
  cp -f "${blddir}/enc/encinit.c" "${INSTALL_DIR}/lib/ruby-static/encinit.c"

  echo "=== Installed CRuby ${RUBY_VERSION} static artifacts ==="
  ls -lh "${INSTALL_DIR}/lib/libruby-static.a" "${INSTALL_DIR}/lib/ruby-static/"
  echo "=== ruby-3ds-libs.txt ==="
  cat "${INSTALL_DIR}/ruby-3ds-libs.txt"
}

ensure_host_deps
download_and_verify_ruby
prepare_source
configure_ruby
build_and_install
echo "DONE: CRuby ${RUBY_VERSION} for Nintendo 3DS installed to ${INSTALL_DIR}"
