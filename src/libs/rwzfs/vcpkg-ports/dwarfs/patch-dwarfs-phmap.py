#!/usr/bin/env python3
"""Points dwarfs at the header-only parallel-hashmap installed by the package manager.

dwarfs fetches parallel-hashmap with FetchContent unless it finds it by compiling a probe against
TRY_RUN_INCLUDE_DIRECTORIES, and vcpkg (and the scripts build) disable FetchContent downloads. This points the probe and
the `phmap` target at RWZ_PHMAP_INCLUDE_DIR. Each replacement must match exactly once.
"""
import pathlib
import sys

REPLACEMENTS = [
    ("CMAKE_FLAGS -DINCLUDE_DIRECTORIES=${TRY_RUN_INCLUDE_DIRECTORIES}",
     "CMAKE_FLAGS -DINCLUDE_DIRECTORIES=${RWZ_PHMAP_INCLUDE_DIR}"),
    ("  add_library(phmap INTERFACE)\n",
     "  add_library(phmap INTERFACE)\n  target_include_directories(phmap INTERFACE \"${RWZ_PHMAP_INCLUDE_DIR}\")\n"),
]


def main() -> None:
    path = pathlib.Path(sys.argv[1]) / "cmake" / "need_phmap.cmake"
    text = path.read_text(encoding="utf-8")
    for old, new in REPLACEMENTS:
        count = text.count(old)
        if count != 1:
            sys.exit(f"need_phmap.cmake: expected exactly one match, found {count}, for:\n{old}")
        text = text.replace(old, new)
    path.write_text(text, encoding="utf-8")
    print("dwarfs: parallel-hashmap taken from RWZ_PHMAP_INCLUDE_DIR")


if __name__ == "__main__":
    main()
