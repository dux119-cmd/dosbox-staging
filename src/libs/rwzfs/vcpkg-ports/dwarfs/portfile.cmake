# dwarfs is not in the vcpkg registry: this overlay port builds it from the upstream release. Its
# dependencies are the ones in vcpkg.json (the same list scripts/deps/versions.sh pins by hand).
#
# SHA512: vcpkg prints the correct value when it first downloads the archive with a mismatch. Replace the
# placeholder with that value before using the port (upstream acceptance needs the real hash).
# Release only, as the rest of rwzfs's dependency build: skips the debug build instead of deleting it.
set(VCPKG_BUILD_TYPE release)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO mhx/dwarfs
    REF "v${VERSION}"
    SHA512 800c406b0e6c317447d6a30fd5d63ea6c4fd4536f411d6ffee74ce071c50fd2400ed231a47c2f618ae555e820f9dad16cfc85bff3b5ce7301495d6c92105db2a
    HEAD_REF master
)

# The same feature set as scripts/deps/dwarfs.sh: zstd and FLAC compression, no FUSE, no optional codecs.
# Python for the source patches: vcpkg finds one, or downloads it (python3 is not always on Windows).
vcpkg_find_acquire_program(PYTHON3)
set(RWZ_PYTHON3 "${PYTHON3}")

if(VCPKG_TARGET_IS_OSX)
    # Apple's libc++ lacks std::chrono::from_stream, which dwarfs's timestamp parser uses.
    vcpkg_execute_required_process(
        COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-apple.py" "${SOURCE_PATH}"
        WORKING_DIRECTORY "${SOURCE_PATH}"
        LOGNAME patch-apple)
    vcpkg_execute_required_process(
        COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-macos-to-chars.py" "${SOURCE_PATH}"
        WORKING_DIRECTORY "${SOURCE_PATH}"
        LOGNAME patch-macos-to-chars)
endif()

# libarchive is not needed: dwarfs uses it only for its filesystem extractor, which rwzfs does not build.
vcpkg_execute_required_process(
    COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-no-libarchive.py" "${SOURCE_PATH}"
    WORKING_DIRECTORY "${SOURCE_PATH}"
    LOGNAME patch-no-libarchive)
vcpkg_execute_required_process(
    COMMAND "${RWZ_PYTHON3}" "${CMAKE_CURRENT_LIST_DIR}/patch-dwarfs-gcc13-chrono.py" "${SOURCE_PATH}"
    WORKING_DIRECTORY "${SOURCE_PATH}"
    LOGNAME patch-gcc13-chrono)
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
        -DWITH_LEGACY_FUSE=OFF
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
