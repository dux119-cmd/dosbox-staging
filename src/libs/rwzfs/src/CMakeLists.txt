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
  io/overlay_posix.cpp
  overlay.cpp
  overlay/cow.cpp
  overlay/host_meta.cpp
  overlay/flatten.cpp
  archive/create_view.cpp
  revise.cpp
  session.cpp
  errors.cpp
)

if(RWZFS_WITH_DWARFS)
  list(APPEND RWZFS_SOURCES archive/dwarfs_backend.cpp mount.cpp)
else()
  list(APPEND RWZFS_SOURCES mount_nodwarfs.cpp)
endif()

add_library(rwzfs ${RWZFS_SOURCES})
target_include_directories(rwzfs PUBLIC "${PROJECT_SOURCE_DIR}/include")
rwzfs_warnings(rwzfs)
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
