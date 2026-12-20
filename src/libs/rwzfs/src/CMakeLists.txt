# The rwzfs library. Layers: fs (paths, the mount table, the working directory), io (the wrappers), overlay (saved
# changes), archive (creating archives), and session (mounting and revising, tying them together).

set(RWZFS_SOURCES
  fs/path.cpp
  fs/archive_path.cpp
  fs/filesystem.cpp
  fs/directory.cpp
  fs/mount_table.cpp
  fs/cwd.cpp
  fs/walk.cpp
  fs/resolve.cpp
  io/posix.cpp
  io/stdio.cpp
  io/archive_io.cpp
  io/archive_glob.cpp
  io/win32.cpp
  io/stat_windows.cpp
  io/overlay_posix.cpp
  overlay.cpp
  overlay/cow.cpp
  overlay/host_meta.cpp
  overlay/flatten.cpp
  archive/create_view.cpp
  archive/sha256.cpp
  revise.cpp
  session.cpp
  mount_common.cpp
  errors.cpp
  c_api.cpp
)

if(RWZFS_WITH_DWARFS)
  list(APPEND RWZFS_SOURCES archive/dwarfs_backend.cpp mount.cpp)
else()
  list(APPEND RWZFS_SOURCES mount_nodwarfs.cpp)
endif()

add_library(rwzfs ${RWZFS_SOURCES})
target_include_directories(rwzfs PUBLIC "${PROJECT_SOURCE_DIR}/include")
rwzfs_warnings(rwzfs)
# The public headers need C++20: consumers get that through the compile feature (non-MSVC; on MSVC the consumer's own
# standard applies). The library's own sources need C++23 (dwarfs), set on the target where CMake chooses the flag.
if(NOT MSVC)
  target_compile_features(rwzfs PUBLIC cxx_std_20)
  set_target_properties(rwzfs PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
endif()
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  # clang-cl: the compatibility warnings for older standards are off, since the library requires C++20.
  target_compile_options(rwzfs PUBLIC
    /clang:-Wno-c++98-compat
    /clang:-Wno-c++98-compat-pedantic
    /clang:-Wno-pre-c++17-compat)
  # Warnings the library does not act on, kept to this target: layout padding, the buffer checks (the buffers are
  # reviewed), template deduction, portability of include paths, and the style checks.
  target_compile_options(rwzfs PRIVATE
    /clang:-Wno-padded
    /clang:-Wno-unsafe-buffer-usage
    /clang:-Wno-unsafe-buffer-usage-in-libc-call
    /clang:-Wno-ctad-maybe-unsupported
    /clang:-Wno-nonportable-system-include-path
    /clang:-Wno-switch-default
    /clang:-Wno-nrvo)
endif()
if(RWZFS_TRACE)
  target_sources(rwzfs PRIVATE trace.cpp)
  target_compile_definitions(rwzfs PRIVATE RWZFS_TRACE=1)
endif()
if(MSVC)
  # The C runtime's fopen is the deliberate, portable call (C4996 asks for fopen_s, which is MSVC-only). Scoped to this
  # target, so a project that vendors rwzfs keeps its own settings.
  target_compile_definitions(rwzfs PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

if(RWZFS_WITH_DWARFS)
  include("${PROJECT_SOURCE_DIR}/cmake/RwzfsDwarfs.cmake")
endif()

# Size-optimized Release (GCC and Clang).
if(RWZFS_SIZE_OPTIMIZED AND NOT MSVC)
  target_compile_options(rwzfs PRIVATE $<$<CONFIG:Release,MinSizeRel>:-Os -ffunction-sections -fdata-sections>)
endif()


if(RWZFS_PCH)
  target_precompile_headers(rwzfs PRIVATE ${RWZFS_PCH_HEADERS})
endif()
