#!/usr/bin/env python3
"""Packages dwarfs's mkdwarfs entry point as an installable library, for rwzfs.

dwarfs builds mkdwarfs_main (the option parsing and the archive creation of the mkdwarfs command) and the tool helpers
(dwarfs_tool) as object libraries, and installs neither. This adds dwarfs_mkdwarfs, a static library of both, and
installs it with the dwarfs export set, together with the tool headers it is declared in. Requires WITH_TOOLS=ON. The
anchor must match exactly once: if dwarfs changes its text, the patch stops and says which line it could not find.

usage: patch-dwarfs-mkdwarfs-lib.py <dwarfs-source-dir>
"""
import pathlib
import sys

ANCHOR = "  target_link_libraries(dwarfsck_main PRIVATE dwarfs_reader)\n"

ADDITION = ANCHOR + """
  # rwzfs: the mkdwarfs entry point (mkdwarfs_main with the tool helpers) as one installable static library.
  add_library(dwarfs_mkdwarfs STATIC $<TARGET_OBJECTS:mkdwarfs_main> $<TARGET_OBJECTS:dwarfs_tool>)
  target_link_libraries(dwarfs_mkdwarfs PUBLIC dwarfs_reader dwarfs_writer dwarfs_rewrite dwarfs_common fmt::fmt)
  # The source tree while building; the installed include directory afterwards (a source path cannot be exported).
  target_include_directories(dwarfs_mkdwarfs PUBLIC
                             $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/tools/include>
                             $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
  install(TARGETS dwarfs_mkdwarfs EXPORT dwarfs-targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
  install(DIRECTORY tools/include/dwarfs DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
"""


def main() -> None:
    path = pathlib.Path(sys.argv[1]) / "CMakeLists.txt"
    text = path.read_text(encoding="utf-8")
    if "add_library(dwarfs_mkdwarfs" in text:
        print("already patched")
        return
    count = text.count(ANCHOR)
    if count != 1:
        sys.exit(f"CMakeLists.txt: expected exactly one match, found {count}, for:\n{ANCHOR}")
    path.write_text(text.replace(ANCHOR, ADDITION, 1), encoding="utf-8")
    print("dwarfs: mkdwarfs entry point packaged as dwarfs_mkdwarfs")


if __name__ == "__main__":
    main()
