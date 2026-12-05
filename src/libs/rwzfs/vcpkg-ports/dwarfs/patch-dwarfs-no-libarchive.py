#!/usr/bin/env python3
"""Removes libarchive from a dwarfs source tree.

dwarfs uses libarchive only for its filesystem extractor (dwarfsextract and its archive-format output). rwzfs does not
use the extractor, so the extractor library is not built, and libarchive is no longer looked up or linked. Each
replacement must match exactly once: if dwarfs changes its text, the patch stops and says which line it could not find.
"""
import pathlib
import sys


def patch(path: pathlib.Path, replacements) -> None:
    text = path.read_text(encoding="utf-8")
    for old, new in replacements:
        count = text.count(old)
        if count != 1:
            sys.exit(f"{path.name}: expected exactly one match, found {count}, for:\n{old}")
        text = text.replace(old, new)
    path.write_text(text, encoding="utf-8")


def main() -> None:
    src = pathlib.Path(sys.argv[1])
    patch(src / "CMakeLists.txt", [
        ("""  if(APPLE)
    if(USE_HOMEBREW_LIBARCHIVE)
      find_program(HOMEBREW_EXE NAMES brew)
      execute_process(
        COMMAND ${HOMEBREW_EXE} --prefix libarchive
        OUTPUT_VARIABLE LIBARCHIVE_PREFIX
        OUTPUT_STRIP_TRAILING_WHITESPACE)
      list(PREPEND CMAKE_PREFIX_PATH ${LIBARCHIVE_PREFIX})
    endif()
  endif()

""", ""),
        ("""  if(USE_SUBDIR_LIBARCHIVE)
    add_compile_definitions(LIBARCHIVE_STATIC)
    add_subdirectory(libarchive EXCLUDE_FROM_ALL)
    add_library(PkgConfig::LIBARCHIVE ALIAS archive_static)
  else()
    pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive>=${LIBARCHIVE_REQUIRED_VERSION})
  endif()
""", ""),
        ("  add_library(dwarfs_extractor ALIAS dwarfs::dwarfs_extractor)\n", ""),
        ("target_link_libraries(${tgt} PRIVATE dwarfs_writer dwarfs_rewrite dwarfs_extractor)",
         "target_link_libraries(${tgt} PRIVATE dwarfs_writer dwarfs_rewrite)"),
    ])
    patch(src / "cmake" / "libdwarfs.cmake", [
        ("""add_library(
  dwarfs_extractor

  src/utility/filesystem_extractor.cpp
  src/utility/filesystem_extractor_archive_format.cpp
)

""", ""),
        ("target_link_libraries(dwarfs_extractor PUBLIC dwarfs_reader)\n", ""),
        ("target_link_libraries(dwarfs_extractor PRIVATE PkgConfig::LIBARCHIVE)\n", ""),
        ("  dwarfs_writer\n  dwarfs_extractor\n  dwarfs_rewrite\n", "  dwarfs_writer\n  dwarfs_rewrite\n"),
    ])
    print("libarchive removed from the dwarfs source tree")


if __name__ == "__main__":
    main()
