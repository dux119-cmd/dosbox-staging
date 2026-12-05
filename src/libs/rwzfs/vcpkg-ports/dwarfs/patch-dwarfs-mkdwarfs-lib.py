#!/usr/bin/env python3
"""Packages dwarfs's mkdwarfs entry point as an installable library, for rwzfs.

dwarfs builds mkdwarfs_main (the option parsing and the archive creation of the mkdwarfs command) and the tool helpers
(dwarfs_tool) as object libraries, and installs neither. This adds dwarfs_mkdwarfs, a static library of both, and
installs it with the dwarfs export set. The dwarfsextract tool is not built: it needs dwarfs_extractor, which
the libarchive patch removes, along with the tool headers that the entry point is declared in. Requires
WITH_TOOLS=ON. Each replacement must match exactly once.
"""
import pathlib
import sys

# dwarfsextract needs dwarfs_extractor, which the libarchive patch removes: the extractor is not built.
TOOLS_LOOP = '  foreach(tgt mkdwarfs dwarfsck dwarfsextract)\n'
TOOLS_LOOP_NEW = '  foreach(tgt mkdwarfs dwarfsck)\n'
EXTRACTOR_LINK = '  target_link_libraries(dwarfsextract_main PRIVATE dwarfs_extractor)\n'
TESTER_LINK = ('  target_link_libraries(dwarfs_tool_main_tester PRIVATE mkdwarfs_main dwarfsck_main dwarfsextract_main)\n',
               '  target_link_libraries(dwarfs_tool_main_tester PRIVATE mkdwarfs_main dwarfsck_main)\n')
ANCHOR = '  target_link_libraries(dwarfsck_main PRIVATE dwarfs_reader)\n'
ADDITION = '''  target_link_libraries(dwarfsck_main PRIVATE dwarfs_reader)

  # rwzfs: the mkdwarfs entry point (mkdwarfs_main with the tool helpers) as one installable static library.
  add_library(dwarfs_mkdwarfs STATIC $<TARGET_OBJECTS:mkdwarfs_main> $<TARGET_OBJECTS:dwarfs_tool>)
  target_link_libraries(dwarfs_mkdwarfs PUBLIC dwarfs_reader dwarfs_writer dwarfs_rewrite dwarfs_common
                        Boost::program_options ${DWARFS_FMT_LIB} range-v3::range-v3)
  # The source tree while building; the installed include directory afterwards (a source path cannot be exported).
  target_include_directories(dwarfs_mkdwarfs PUBLIC
                             $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/tools/include>
                             $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
  install(TARGETS dwarfs_mkdwarfs EXPORT dwarfs-targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
  install(DIRECTORY tools/include/dwarfs DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
'''


def main() -> None:
    path = pathlib.Path(sys.argv[1]) / "CMakeLists.txt"
    text = path.read_text(encoding="utf-8")
    for old, new in [(TOOLS_LOOP, TOOLS_LOOP_NEW), (EXTRACTOR_LINK, ''), TESTER_LINK, (ANCHOR, ADDITION)]:
        count = text.count(old)
        if count != 1:
            sys.exit(f"CMakeLists.txt: expected exactly one match, found {count}, for:\n{old}")
        text = text.replace(old, new, 1)
    path.write_text(text, encoding="utf-8")
    print("dwarfs: mkdwarfs entry point packaged as dwarfs_mkdwarfs")


if __name__ == "__main__":
    main()
