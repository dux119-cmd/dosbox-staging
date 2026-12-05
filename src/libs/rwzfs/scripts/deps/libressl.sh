#!/usr/bin/env bash
# libressl: libcrypto only (dwarfs hashes with it), static. Optimization: size. Versions: versions.sh.
# Run by build-all.sh; can also be run alone with DEPS_PREFIX set.
DEP_OPTIMIZE=size
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"

build_libressl() {
  local src="$DEPS_WORK/libressl-$LIBRESSL_VERSION"
  fetch_archive "https://github.com/libressl/portable/releases/download/v$LIBRESSL_VERSION/libressl-$LIBRESSL_VERSION.tar.gz" \
    "libressl-$LIBRESSL_VERSION.tar.gz" gz "$LIBRESSL_SHA256"
  # The minimum: no apps, no tests, and no assembler (which would need nasm). cmake_dep already builds static libraries.
  cmake_dep libressl "$src" -DLIBRESSL_APPS=OFF -DLIBRESSL_TESTS=OFF -DENABLE_ASM=OFF
  # Stop here if no libcrypto was installed (a missing one only surfaces later, as pkg-config failing for dwarfs).
  # The name varies: libcrypto.a on Unix, crypto.lib or libcrypto.lib under MSVC; lib or lib64 by platform.
  if [[ -z "$(compgen -G "$DEPS_PREFIX/lib*/*crypto*" || true)" ]]; then
    echo "error: libressl installed no libcrypto under $DEPS_PREFIX/lib or lib64" >&2
    exit 1
  fi
}

dep_main libressl build_libressl
