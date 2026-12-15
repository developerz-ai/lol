# Precompiled headers for the inner loop (LOL_PCH, on in the debug preset).
#
# lol_core and lol_tests each precompile one header of the heavy, stable headers their sources
# include most: the standard library, Boost.Asio/Beast/JSON, fmt, spdlog and (tests) Catch2.
# Those headers change only when vcpkg.json does, so the PCH is built once per configure and every
# translation unit skips re-parsing them.
#
# The gate presets (asan, tsan) leave it off on purpose: a PCH is force-included into every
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
# boost_impl.cpp compiles Asio's and Beast's implementation; it must not see them pre-included.
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/boost_impl.cpp PROPERTIES
  SKIP_PRECOMPILE_HEADERS ON)
if(TARGET lol_tests)
  lol_pch(lol_tests tests.hpp)
endif()
