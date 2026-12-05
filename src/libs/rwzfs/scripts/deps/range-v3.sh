#!/usr/bin/env bash
# range-v3: hash maps (header-only use). Optimization: size. Versions: versions.sh.
# Run by build-all.sh; can also be run alone with DEPS_PREFIX set.
DEP_OPTIMIZE=size
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"

build_range_v3() {
  local src
  src=$(fetch_tag range-v3 "$RANGE_V3_REPO" "$RANGE_V3_TAG")
  cmake_dep range-v3 "$src" -DRANGE_V3_TESTS=OFF -DRANGE_V3_EXAMPLES=OFF -DRANGE_V3_PERF=OFF
}

dep_main range-v3 build_range_v3
