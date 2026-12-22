# Precompiled headers (LOL_PCH, off by default: -DLOL_PCH=ON to try them).
#
# Measured on this tree (December 2026, GCC 16, 8 cores): a loss, so off. A cold debug build took
# 230 s with the PCH against 162 s without, and a ccache-warm clean build 38 s against 11 s: every
# translation unit loads the whole Boost.Asio/Beast/JSON image whether it uses it or not, and the
# .gch embeds absolute paths, so a sibling worktree's ccache hits stop. Re-measure once most of
# lol includes Asio (agent, provider, net) before turning it on.
#
# A PCH of the standard library alone does save, 1.0 to 1.3 s of CPU a file (kv.cpp 3.3 s against
# 2.1 s, router.cpp 6.7 s against 5.8 s, medians of 3), but it ends the same shared hits: off too.
#
# lol_core, lol_kernels (part of it) and lol_tests each precompile one header of the heavy, stable
# headers their sources include most: the standard library, Boost.Asio/Beast/JSON and (tests) Catch2.
# Those headers change only when vcpkg.json does, so the PCH is built once per configure and every
# translation unit skips re-parsing them.
#
# The gate presets (asan, tsan) must stay without it: a PCH is force-included into every
# translation unit, so a missing #include compiles with it and fails without it. The gate builds
# every file from its own includes, so a header that is not self-contained stays red.
#
# ccache: cmake/speed.cmake adds the sloppiness a PCH needs; Clang also stamps the build time into
# the .pch unless told not to, which this file turns off. So a PCH build keeps its ccache hits.

if(NOT LOL_PCH)
  return()
endif()

set(LOL_PCH_DIR ${CMAKE_CURRENT_LIST_DIR}/pch)

# lol_pch(<target> <header>): precompile <header> for <target>'s own sources.
function(lol_pch target header)
  target_precompile_headers(${target} PRIVATE ${LOL_PCH_DIR}/${header})
  target_compile_options(${target} PRIVATE
    $<$<CXX_COMPILER_ID:Clang>:SHELL:-Xclang -fno-pch-timestamp>)
endfunction()

lol_pch(lol_core core.hpp)
lol_pch(lol_kernels core.hpp)
# boost_impl.cpp compiles Asio's and Beast's implementation; it must not see them pre-included.
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/boost_impl.cpp PROPERTIES
  SKIP_PRECOMPILE_HEADERS ON)
if(TARGET lol_tests)
  lol_pch(lol_tests tests.hpp)
endif()
