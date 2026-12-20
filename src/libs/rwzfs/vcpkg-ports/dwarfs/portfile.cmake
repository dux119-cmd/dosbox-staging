# dwarfs is not in the vcpkg registry: this overlay port builds it from the dux119-cmd fork (branch
# dx/cdimage-categorizer-main, pinned here to one commit). Its dependencies are the ones in vcpkg.json (the same list
# scripts/deps/versions.sh pins by hand).
# Release only, as the rest of rwzfs's dependency build: skips the debug build instead of deleting it.
set(VCPKG_BUILD_TYPE release)

set(REPO "https://github.com/dux119-cmd/dwarfs.git")
set(BRANCH "dx/cdimage-categorizer-main")

vcpkg_find_acquire_program(GIT)

execute_process(
    COMMAND "${GIT}" ls-remote "${REPO}" "refs/heads/${BRANCH}"
    OUTPUT_VARIABLE REMOTE_REF
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY
)

string(REGEX MATCH "^[0-9a-f]+" COMMIT "${REMOTE_REF}")

if(NOT COMMIT)
    message(FATAL_ERROR "Unable to resolve ${BRANCH}")
endif()

vcpkg_from_git(
    OUT_SOURCE_PATH SOURCE_PATH
    URL "${REPO}"
    REF "${COMMIT}"
)

# The same feature set as scripts/deps/dwarfs.sh: zstd and FLAC compression, no FUSE, no optional codecs.
# Python for the source patches: vcpkg finds one, or downloads it (python3 is not always on Windows).
vcpkg_find_acquire_program(PYTHON3)
set(RWZ_PYTHON3 "${PYTHON3}")

if(VCPKG_TARGET_IS_OSX)
    # macOS 12 lacks std::to_chars for floating point, which the JSON writer uses.
    vcpkg_execute_required_process(
        COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-macos-to-chars.py" "${SOURCE_PATH}"
        WORKING_DIRECTORY "${SOURCE_PATH}"
        LOGNAME patch-macos-to-chars)
endif()

vcpkg_execute_required_process(
    COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-msvc-runtime.py" "${SOURCE_PATH}"
    WORKING_DIRECTORY "${SOURCE_PATH}"
    LOGNAME patch-msvc-runtime)
vcpkg_execute_required_process(
    COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-mkdwarfs-lib.py" "${SOURCE_PATH}"
    WORKING_DIRECTORY "${SOURCE_PATH}"
    LOGNAME patch-mkdwarfs-lib)

# dwarfs fetches parallel-hashmap with FetchContent unless it finds it by compiling a probe against
# TRY_RUN_INCLUDE_DIRECTORIES, and vcpkg disables FetchContent downloads. Point the probe, and the
# `phmap` target, at the header-only parallel-hashmap port instead.
vcpkg_execute_required_process(
    COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-phmap.py" "${SOURCE_PATH}"
    WORKING_DIRECTORY "${SOURCE_PATH}"
    LOGNAME patch-phmap)

# liblzma is linked statically on Windows: its headers must then drop the DLL import declarations (LZMA_API_STATIC).
set(RWZ_LZMA_FLAGS "")
if(VCPKG_TARGET_IS_WINDOWS)
  set(RWZ_LZMA_FLAGS "-DCMAKE_C_FLAGS=/DLZMA_API_STATIC" "-DCMAKE_CXX_FLAGS=/EHsc /GR /DLZMA_API_STATIC")
endif()
vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        # The release tarball ships generated version files; the GitHub tag archive does not.
        -DNIXPKGS_DWARFS_VERSION_OVERRIDE=v${VERSION}
        -DRWZ_PHMAP_INCLUDE_DIR=${CURRENT_INSTALLED_DIR}/include
        # BLAKE3 is compiled into libdwarfs_common. A system BLAKE3 would leave its symbols to the consumer,
        # and rwzfs links the dwarfs static libraries by name, without libblake3.
        -DFORCE_BUNDLED_BLAKE3=ON
        -DWITH_LIBDWARFS=ON
        -DWITH_TOOLS=ON
        ${RWZ_LZMA_FLAGS}
        -DWITH_TESTS=OFF
        -DWITH_BENCHMARKS=OFF
        -DWITH_FUZZ=OFF
        -DWITH_EXAMPLE=OFF
        -DWITH_DEV_TOOLS=OFF
        -DWITH_FUSE_DRIVER=OFF
        -DWITH_FUSE_EXTRACT_BINARY=OFF
        -DWITH_DESKTOP_INTEGRATION=OFF
        -DWITH_MAN_PAGES=OFF
        -DWITH_MAN_OPTION=OFF
        -DWITH_PXATTR=OFF
        -DWITH_UNIVERSAL_BINARY=OFF
        -DTRY_ENABLE_FLAC=ON
        -DTRY_ENABLE_LZ4=OFF
        -DTRY_ENABLE_LZMA=ON
        -DTRY_ENABLE_BROTLI=OFF
        -DENABLE_RICEPP=OFF
        -DUSE_JEMALLOC=OFF
        -DUSE_MIMALLOC=OFF
        -DENABLE_PERFMON=OFF
        # The fork's own switch for its extractor: no libarchive, so libarchive is neither looked up nor linked.
        -DDISABLE_FILESYSTEM_EXTRACTOR_FORMAT=ON
        -DENABLE_STACKTRACE=OFF
        -DDISABLE_CCACHE=ON
)

vcpkg_cmake_install()

if(EXISTS "${CURRENT_PACKAGES_DIR}/lib/cmake/dwarfs")
    vcpkg_cmake_config_fixup(PACKAGE_NAME dwarfs CONFIG_PATH lib/cmake/dwarfs)
endif()

if(EXISTS "${SOURCE_PATH}/LICENSE")
    file(INSTALL "${SOURCE_PATH}/LICENSE" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}" RENAME copyright)
endif()
