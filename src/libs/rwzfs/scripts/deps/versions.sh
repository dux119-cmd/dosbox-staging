#!/usr/bin/env bash
# Pinned versions of every managed dependency, dwarfs included. This is the only place a version
# changes. Sourced by common.sh; not run directly.
#
# Git-pinned libraries: <NAME>_REPO is a GitHub owner/name, <NAME>_TAG a tag. git verifies the objects
# on clone. <NAME>_VERSION is the version number written into generated .pc files (Windows).
# Changing any value changes the recipe: CMake rebuilds the managed dependencies.

ZLIB_REPO=madler/zlib;                    ZLIB_TAG=v1.4;          ZLIB_VERSION=1.4
ZSTD_REPO=facebook/zstd;                  ZSTD_TAG=v1.6.0;        ZSTD_VERSION=1.6.0
XXHASH_REPO=Cyan4973/xxHash;              XXHASH_TAG=v0.8.4;      XXHASH_VERSION=0.8.4
XZ_REPO=tukaani-project/xz;               XZ_TAG=v5.8.5;          XZ_VERSION=5.8.5
FMT_REPO=fmtlib/fmt;                      FMT_TAG=12.2.1
FLAC_REPO=xiph/flac;                      FLAC_TAG=1.5.0;         FLAC_VERSION=1.5.0
# The release tarball, not the tag archive: LibreSSL generates files (VERSION, opensslconf.h, the symbol lists) that only the tarball has.
LIBRESSL_VERSION=4.4.1;  LIBRESSL_SHA256=290cdf1b53c086255dc302f118b98602a444e9ae6d11e9bfdd8c9b1b60aa3a22
UTFCPP_REPO=nemtrif/utfcpp;               UTFCPP_TAG=v5.0.1
JSON_REPO=nlohmann/json;                  JSON_TAG=v3.12.0
PHMAP_REPO=greg7mdp/parallel-hashmap;     PHMAP_TAG=v2.1.0
RANGE_V3_REPO=ericniebler/range-v3;       RANGE_V3_TAG=0.12.0
GTEST_REPO=google/googletest;             GTEST_TAG=v1.18.0
# dwarfs is the dux119-cmd fork, branch DWARFS_TAG (a branch, not a tag: it moves). DWARFS_VERSION is the version
# number CMake records (the fork's own tags do not give it).
DWARFS_REPO=dux119-cmd/dwarfs;            DWARFS_TAG=dx/cdimage-categorizer-main;  DWARFS_VERSION=0.16.0

# Release archives (not git): the URL, the file name and the SHA-256 are pinned here. A download whose
# hash does not match stops the build before anything is extracted.
BOOST_VERSION=1.93.0
BOOST_URL="https://github.com/boostorg/boost/releases/download/boost-${BOOST_VERSION}/boost-${BOOST_VERSION}-cmake.tar.xz"
BOOST_SHA256=86e28244650fe9204838a7e74fd08e3a31ba4913cafe9cd9e4da30fa192646e5
