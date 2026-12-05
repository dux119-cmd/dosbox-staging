#!/usr/bin/env python3
"""Lets the top-level project choose the MSVC runtime, and keeps dwarfs's warnings from failing a consumer's build.

- cmake/compile.cmake forces the static runtime (/MT) for MSVC. This removes that setting and the cache variable that
  only described it, so the runtime is the MSVC default and whatever the top-level project (or the vcpkg toolchain)
  sets.
- CMakeLists.txt makes warnings errors (/WX) for some targets. Those warnings are in dwarfs and its third-party headers,
  not in the code a consumer builds, so they are not errors here.

- The MSVC definitions include LZMA_API_STATIC: liblzma is linked statically, so its headers must not declare DLL
  imports (the lzma.cpp objects would reference __imp_lzma_* symbols that a static liblzma does not provide).

Each replacement must match exactly once in its file.
"""
import pathlib
import sys

REPLACEMENTS = {
    "cmake/compile.cmake": [
        # liblzma is linked statically: its headers must drop the DLL import declarations, for every MSVC target.
        ('  add_compile_definitions(_WIN32_WINNT=0x0601 WINVER=0x0601)',
         '  add_compile_definitions(_WIN32_WINNT=0x0601 WINVER=0x0601 LZMA_API_STATIC)'),
        ('  # Apply /MT or /MTd  (multithread, static version of the run-time library)\n'
         '  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")\n', ''),
        ('  set(MSVC_USE_STATIC_RUNTIME ON CACHE BOOL "static build")\n', ''),
    ],
    "CMakeLists.txt": [
        ('target_compile_options(${tgt} PRIVATE /WX)', '# (rwzfs: warnings are not errors in dwarfs)'),
    ],
}


def main() -> None:
    root = pathlib.Path(sys.argv[1])
    for name, replacements in REPLACEMENTS.items():
        path = root / name
        text = path.read_text(encoding="utf-8")
        for old, new in replacements:
            count = text.count(old)
            if count != 1:
                sys.exit(f"{name}: expected exactly one match, found {count}, for:\n{old}")
            text = text.replace(old, new)
        path.write_text(text, encoding="utf-8")
    print("dwarfs: MSVC runtime left to the top-level project; warnings are not errors")


if __name__ == "__main__":
    main()
