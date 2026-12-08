set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_PROVIDED_FORTRAN ON)

# ORDER 57: link zlib statically so qcore-image adds no side-by-side DLL
# beside qassimz-ipc-worker.exe, keeping SYSTEM32_ONLY (/DEPENDENTLOADFLAG:0x800)
# intact.
if(PORT STREQUAL "zlib")
  set(VCPKG_LIBRARY_LINKAGE static)
endif()
