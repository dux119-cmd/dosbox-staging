#!/usr/bin/env bash
# dwarfs (libdwarfs: reader and writer), built against the dependencies in DEPS_PREFIX. Installs into
# DWARFS_PREFIX, which defaults to DEPS_PREFIX: one prefix for everything, so CMake finds it all.
# Versions: versions.sh (DWARFS_TAG). Run last by build-all.sh.
#
# Feature set: zstd, lzma and FLAC compression. LZ4, Brotli, RICEPP, FUSE, man pages and desktop
# integration are off. The command-line tools are built, and the mkdwarfs entry point is packaged as the
# dwarfs_mkdwarfs library: rwzfs creates archives through it, with the mkdwarfs command's own options and defaults.
DEP_OPTIMIZE=size
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"

DWARFS_PREFIX="$(to_native "${DWARFS_PREFIX:-$DEPS_PREFIX}")"

# The source patches the vcpkg port applies (vcpkg-ports/dwarfs), in the same order: no libarchive, GCC 13 time parsing,
# the runtime left to the top-level project, and (macOS only) the floating-point and macOS 12 fixes. Applied once per
# source tree: each patch must match exactly once, so a second run would fail.
apply_dwarfs_patches() { # source dir
  local src="$1" ports py
  if [[ -f "$src/.rwz-patched" ]]; then return; fi
  ports="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/vcpkg-ports/dwarfs"
  py="$(command -v python3 || command -v python)"
  # The port's order: on macOS the Apple patches first (the GCC 13 patch expects their text), then the rest.
  if [[ "$(uname -s)" == Darwin ]]; then
    "$py" "$ports/patch-dwarfs-apple.py" "$src"
    "$py" "$ports/patch-dwarfs-macos-to-chars.py" "$src"
  fi
  "$py" "$ports/patch-dwarfs-no-libarchive.py" "$src"
  "$py" "$ports/patch-dwarfs-gcc13-chrono.py" "$src"
  "$py" "$ports/patch-dwarfs-msvc-runtime.py" "$src"
  "$py" "$ports/patch-dwarfs-mkdwarfs-lib.py" "$src"
  "$py" "$ports/patch-dwarfs-phmap.py" "$src"
  touch "$src/.rwz-patched"
}

build_dwarfs() {
  local src="$DEPS_WORK/dwarfs-src" build="$DEPS_WORK/dwarfs-build"
  local opt_flags="-Os -DNDEBUG -ffunction-sections -fdata-sections"
  local msvc_args=()
  if [[ $IS_WINDOWS == 1 ]]; then
    # FLAC__NO_DLL: FLAC is linked statically. Passing CMAKE_CXX_FLAGS replaces CMake's MSVC defaults (which include
    # /EHsc), so -EHsc is set here explicitly.
    msvc_args=(${MSVC_RUNTIME[@]+"${MSVC_RUNTIME[@]}"} -DCMAKE_C_FLAGS="-DFLAC__NO_DLL"
               -DCMAKE_CXX_FLAGS="-EHsc -DFLAC__NO_DLL")
    opt_flags=""  # MSVC: MinSizeRel selects size optimization; no GCC flags
  fi
  # dwarfs keeps its own flags (no hidden visibility), as it always has.
  export CFLAGS="$opt_flags" CXXFLAGS="$opt_flags"

  src=$(fetch_tag dwarfs-src "$DWARFS_REPO" "$DWARFS_TAG")
  apply_dwarfs_patches "$src"
  rm -rf "$build"

  # With an external prefix (vcpkg), CMake searches it, and the library suffix is the platform's default
  # (vcpkg's static triplets install .a / .lib). Without one, only the managed .a / .lib files are used.
  local prefix_path="$DEPS_PREFIX" suffix_args=(-DCMAKE_FIND_LIBRARY_SUFFIXES="$LIB_SUFFIX")
  if [[ -n "$DEPS_EXTERNAL_PREFIX" ]]; then
    prefix_path="$DEPS_PREFIX;$DEPS_EXTERNAL_PREFIX"
    suffix_args=()
  fi
  # liblzma is linked statically on Windows: its headers must then drop the DLL import declarations (LZMA_API_STATIC).
  local lzma_flags=()
  [[ $IS_WINDOWS == 1 ]] && lzma_flags=(-DCMAKE_C_FLAGS=/DLZMA_API_STATIC -DCMAKE_CXX_FLAGS="/EHsc /GR /DLZMA_API_STATIC")
  cmake -S "$src" -B "$build" ${GEN[@]+"${GEN[@]}"} ${lzma_flags[@]+"${lzma_flags[@]}"} \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    ${msvc_args[@]+"${msvc_args[@]}"} \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DCMAKE_PREFIX_PATH="$prefix_path" \
    -DCMAKE_INSTALL_PREFIX="$DWARFS_PREFIX" \
    ${suffix_args[@]+"${suffix_args[@]}"} \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DNIXPKGS_DWARFS_VERSION_OVERRIDE="$DWARFS_TAG" -DRWZ_PHMAP_INCLUDE_DIR="$DEPS_PREFIX/include" \
    -DWITH_LIBDWARFS=ON -DWITH_TOOLS=ON \
    -DWITH_TESTS=OFF -DWITH_BENCHMARKS=OFF -DWITH_FUZZ=OFF -DWITH_EXAMPLE=OFF -DWITH_DEV_TOOLS=OFF \
    -DWITH_FUSE_DRIVER=OFF -DWITH_FUSE_EXTRACT_BINARY=OFF -DWITH_LEGACY_FUSE=OFF \
    -DWITH_DESKTOP_INTEGRATION=OFF -DWITH_MAN_PAGES=OFF -DWITH_MAN_OPTION=OFF -DWITH_PXATTR=OFF \
    -DWITH_UNIVERSAL_BINARY=OFF \
    -DTRY_ENABLE_FLAC=ON \
    -DTRY_ENABLE_LZ4=OFF -DTRY_ENABLE_LZMA=ON -DTRY_ENABLE_BROTLI=OFF -DENABLE_RICEPP=OFF \
    -DUSE_JEMALLOC=OFF -DUSE_MIMALLOC=OFF -DENABLE_PERFMON=OFF \
    -DDISABLE_FILESYSTEM_EXTRACTOR_FORMAT=ON \
    -DENABLE_STACKTRACE=OFF -DDISABLE_CCACHE=ON
  cmake --build "$build" --parallel "$JOBS"
  cmake --install "$build"

  local lib cand found
  for lib in libdwarfs_reader libdwarfs_writer libdwarfs_common libdwarfs_decompressor libdwarfs_compressor; do
    # MSVC names static libraries without the lib prefix only in some configurations; accept both.
    found=0
    for cand in "$DWARFS_PREFIX/lib/$lib$LIB_SUFFIX" "$DWARFS_PREFIX/lib/$lib.lib" "$DWARFS_PREFIX/lib/${lib#lib}$LIB_SUFFIX"; do
      [[ -f "$cand" ]] && found=1 && break
    done
    [[ $found == 1 ]] || { echo "error: missing $DWARFS_PREFIX/lib/$lib$LIB_SUFFIX" >&2; exit 1; }
  done
  test -f "$DWARFS_PREFIX/include/dwarfs/writer/filesystem_writer.h" || {
    echo "error: dwarfs headers are incomplete under $DWARFS_PREFIX/include" >&2
    exit 1
  }
  # lzma is optional in dwarfs (TRY_ENABLE_LZMA): without liblzma it is silently left out, and the archive profiles
  # that use lzma then fail to write. Stop here instead.
  grep -q "define DWARFS_HAVE_LIBLZMA 1" "$DWARFS_PREFIX/include/dwarfs/config.h" || {
    echo "error: dwarfs was built without lzma (liblzma not found through pkg-config under $DEPS_PREFIX)" >&2
    exit 1
  }
  echo "dwarfs installed under $DWARFS_PREFIX (tools in $DWARFS_PREFIX/bin)"
}

dep_main dwarfs build_dwarfs
