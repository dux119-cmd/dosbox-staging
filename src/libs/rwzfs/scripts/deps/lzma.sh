#!/usr/bin/env bash
# lzma: LZMA2 compression (dwarfs's lzma:level=N compressor, used for small archives). Optimization: speed (decoding
# speed matters when a game reads its data). Versions: versions.sh. Run by build-all.sh; can also be run alone with
# DEPS_PREFIX set.
DEP_OPTIMIZE=speed
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"

build_lzma() {
  local src
  src=$(fetch_tag lzma "$XZ_REPO" "$XZ_TAG")
  # The liblzma library only: the xz, xzdec and lzmainfo tools and the translations are not needed.
  cmake_dep lzma "$src" -DBUILD_SHARED_LIBS=OFF -DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF -DXZ_TOOL_LZMADEC=OFF \
    -DXZ_TOOL_LZMAINFO=OFF -DXZ_TOOL_SCRIPTS=OFF -DXZ_NLS=OFF
}

dep_main lzma build_lzma
