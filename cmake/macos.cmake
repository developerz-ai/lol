# What a macOS build needs before project(): the oldest macOS it runs on, the same version as in lol's
# own vcpkg triplet (ci/triplets/arm64-osx.cmake). docs/decisions/022-macos-arm64.md has the why.
cmake_host_system_information(RESULT lol_host_os QUERY OS_NAME)
if(NOT lol_host_os STREQUAL "macOS")
  return()
endif()
set(CMAKE_OSX_DEPLOYMENT_TARGET 15.0 CACHE STRING "Oldest macOS the binary runs on")
