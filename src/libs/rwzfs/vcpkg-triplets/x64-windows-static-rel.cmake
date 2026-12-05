# Static libraries and the dynamic CRT (/MD), release only. This is the runtime of DOSBox's own triplet
# (x64-windows-static, dynamic CRT), so rwzfs and its dependencies build the same way as DOSBox does.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)
