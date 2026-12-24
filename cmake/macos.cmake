# What a macOS build needs before project(): the oldest macOS it runs on and lol's own vcpkg triplet
# (ci/triplets/arm64-osx.cmake, which names the same version). Every macOS build uses both, so one
# built on a laptop is the one CI graded. docs/decisions/022-macos-arm64.md has the why.
cmake_host_system_information(RESULT lol_host_os QUERY OS_NAME)
if(NOT lol_host_os STREQUAL "macOS")
  return()
endif()
set(CMAKE_OSX_DEPLOYMENT_TARGET 15.0 CACHE STRING "Oldest macOS the binary runs on")
set(VCPKG_OVERLAY_TRIPLETS ${CMAKE_CURRENT_LIST_DIR}/../ci/triplets CACHE STRING "lol's own vcpkg triplets")
