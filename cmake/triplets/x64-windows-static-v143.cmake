# vcpkg triplet for skqe's optional PostgreSQL support (SKQE_PG) on Windows: static libraries with the static CRT (/MT,
# skqe's default), built with the MSVC 14.44 (v143) toolset. Install with
#   vcpkg install libpq:x64-windows-static-v143 --overlay-triplets=<skqe>/cmake/triplets
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_PLATFORM_TOOLSET v143)
set(VCPKG_PLATFORM_TOOLSET_VERSION 14.44)
