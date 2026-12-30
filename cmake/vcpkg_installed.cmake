# How vcpkg builds the dependencies, and where to. Included before project(), where the vcpkg
# toolchain reads both.
#
# lol's own triplets, in every build: dev and CI test the SQLite and the OpenSSL that ship, and each
# package is built once, not a second time at -O0.
set(VCPKG_OVERLAY_TRIPLETS ${CMAKE_CURRENT_LIST_DIR}/../ci/triplets CACHE STRING "lol's own vcpkg triplets")

# One vcpkg_installed tree per dependency set, shared by every checkout and worktree on the box.
#
# A new worktree would otherwise unpack every package from the binary cache into its own
# build/vcpkg_installed (about 40 s and 1 GB each). The tree is keyed by everything that decides
# its contents: vcpkg.json (dependencies and baseline), vcpkg-configuration.json, the overlay ports, the manifest features and
# the compiler (vcpkg's package ABI includes it) and the triplets. Two checkouts with the same key get byte-identical
# trees, so sharing one is safe; a branch that changes vcpkg.json gets a tree of its own instead of
# rewriting the one its neighbours compile against. vcpkg's own lock serialises concurrent installs.
# The key is recomputed on every configure (a normal variable, which the toolchain prefers over its
# cache entry), so switching branches in one checkout follows the manifest. -DLOL_SHARED_VCPKG=OFF
# keeps vcpkg's default, build/vcpkg_installed.
#
# A CI runner has one checkout and shares nothing, and the key would cost it its caches: ccache and
# clang-tidy's cache go by a header's path, so one patch to one port (#171, isocline) moved every
# header and every leg compiled all of lol anew. Under the build dir the path stays, and only what
# includes a header that changed is compiled.
#
# Nor does a build with a toolchain file that is not vcpkg's own share one: that file may set any
# triplet, and only inside project().
if(DEFINED ENV{GITHUB_ACTIONS}
   OR (CMAKE_TOOLCHAIN_FILE AND NOT CMAKE_TOOLCHAIN_FILE MATCHES "/scripts/buildsystems/vcpkg\\.cmake$"))
  set(lol_share_vcpkg OFF)
else()
  set(lol_share_vcpkg ON)
endif()
option(LOL_SHARED_VCPKG "Share vcpkg_installed across checkouts, keyed by the dependency set" ${lol_share_vcpkg})
if(NOT LOL_SHARED_VCPKG)
  return()
endif()
# An install root someone chose (-DVCPKG_INSTALLED_DIR=...) wins; only the one this file picked
# last time (LOL_SHARED_VCPKG_DIR) is recomputed.
if(DEFINED CACHE{VCPKG_INSTALLED_DIR} AND NOT "$CACHE{VCPKG_INSTALLED_DIR}" STREQUAL "$CACHE{LOL_SHARED_VCPKG_DIR}")
  return()
endif()

# The compiler as a resolved path: CMake's own choice once cached, else what it will pick ($CXX,
# else c++), so the first configure and every re-run agree.
if(DEFINED CACHE{CMAKE_CXX_COMPILER})
  set(lol_cxx ${CMAKE_CXX_COMPILER})
elseif(DEFINED ENV{CXX})
  find_program(lol_cxx NAMES $ENV{CXX} NO_CACHE)
else()
  find_program(lol_cxx NAMES c++ NO_CACHE)
endif()
if(lol_cxx)
  file(REAL_PATH ${lol_cxx} lol_cxx)
endif()
# The triplets decide what lands in the tree; unset, vcpkg picks them from the host. It does so inside
# project(), and caches the target's: the first configure works out the same one here, as every later
# one finds it in the cache and would name another tree.
cmake_host_system_information(RESULT lol_host_arch QUERY OS_PLATFORM)
set(lol_triplet "${VCPKG_TARGET_TRIPLET}")
if(NOT lol_triplet)
  cmake_host_system_information(RESULT lol_triplet_os QUERY OS_NAME)
  string(REGEX REPLACE "^(x86_64|amd64)$" "x64" lol_triplet "${lol_host_arch}")
  string(REGEX REPLACE "^aarch64$" "arm64" lol_triplet "${lol_triplet}")
  if(lol_triplet_os STREQUAL "macOS")
    string(APPEND lol_triplet "-osx")
  else()
    string(APPEND lol_triplet "-linux")
  endif()
endif()
set(lol_vcpkg_key_inputs
  "${VCPKG_MANIFEST_FEATURES}|${lol_cxx}|${lol_triplet}|${VCPKG_HOST_TRIPLET}|$ENV{VCPKG_DEFAULT_TRIPLET}|$ENV{VCPKG_DEFAULT_HOST_TRIPLET}|${lol_host_arch}|")
file(READ ${CMAKE_CURRENT_LIST_DIR}/../vcpkg.json lol_manifest)
string(APPEND lol_vcpkg_key_inputs "${lol_manifest}")
# Registries and their baselines, when the repo has a vcpkg-configuration.json.
if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/../vcpkg-configuration.json)
  file(READ ${CMAKE_CURRENT_LIST_DIR}/../vcpkg-configuration.json lol_vcpkg_config)
  string(APPEND lol_vcpkg_key_inputs "|${lol_vcpkg_config}")
endif()
file(GLOB_RECURSE lol_ports RELATIVE ${CMAKE_CURRENT_LIST_DIR}/.. ${CMAKE_CURRENT_LIST_DIR}/../vcpkg-ports/*)
list(SORT lol_ports)
foreach(port IN LISTS lol_ports)
  file(SHA256 ${CMAKE_CURRENT_LIST_DIR}/../${port} lol_port_hash)
  string(APPEND lol_vcpkg_key_inputs "|${port}=${lol_port_hash}")
endforeach()
# A triplet of lol's own (ci/triplets) decides how every package is built.
if(VCPKG_OVERLAY_TRIPLETS)
  file(GLOB lol_triplets ${VCPKG_OVERLAY_TRIPLETS}/*.cmake)
  foreach(triplet IN LISTS lol_triplets)
    file(SHA256 ${triplet} lol_triplet_hash)
    string(APPEND lol_vcpkg_key_inputs "|${lol_triplet_hash}")
  endforeach()
endif()
string(SHA256 lol_vcpkg_key "${lol_vcpkg_key_inputs}")
string(SUBSTRING ${lol_vcpkg_key} 0 16 lol_vcpkg_key)

if(DEFINED ENV{XDG_CACHE_HOME})
  set(lol_cache_home $ENV{XDG_CACHE_HOME})
else()
  set(lol_cache_home $ENV{HOME}/.cache)
endif()
set(VCPKG_INSTALLED_DIR ${lol_cache_home}/lol-vcpkg-installed/${lol_vcpkg_key})
# find_package remembers where it found each package. Under a new key those answers name the old tree,
# and the build would go on compiling against the packages from before the change.
if(NOT "$CACHE{LOL_SHARED_VCPKG_DIR}" STREQUAL "" AND NOT "$CACHE{LOL_SHARED_VCPKG_DIR}" STREQUAL "${VCPKG_INSTALLED_DIR}")
  get_cmake_property(lol_cached CACHE_VARIABLES)
  foreach(var IN LISTS lol_cached)
    string(FIND "$CACHE{${var}}" "$CACHE{LOL_SHARED_VCPKG_DIR}/" lol_at)
    if(NOT lol_at EQUAL -1)
      unset(${var} CACHE)
    endif()
  endforeach()
endif()
set(LOL_SHARED_VCPKG_DIR ${VCPKG_INSTALLED_DIR} CACHE INTERNAL "the shared vcpkg_installed tree picked last")
