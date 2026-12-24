# Build speed for the inner loop: ccache shared by every worktree, a fast linker, split DWARF.
# Included before any target is created (a launcher is read when a target is), after lol_options.
# PCH lives in cmake/pch.cmake (it needs the targets).

# ---- ccache ----------------------------------------------------------------------------
# One cache for the main checkout and every .claude/worktrees/* checkout of it: base_dir makes the
# absolute paths under the main checkout relative to the build dir, and hash_dir=false leaves the
# build dir out of the hash, so a new worktree's first build is mostly hits. The cost: a hit taken
# from a sibling worktree carries that worktree's paths in debug info and __FILE__.
# ccache >= 4.8 takes these as KEY=VALUE before the compiler, scoped to this build.
find_program(LOL_CCACHE ccache)
if(LOL_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  set(CMAKE_CXX_COMPILER_LAUNCHER ${LOL_CCACHE})
  execute_process(COMMAND ${LOL_CCACHE} --version OUTPUT_VARIABLE lol_ccache_version ERROR_QUIET)
  string(REGEX MATCH "version ([0-9]+\\.[0-9]+)" lol_ccache_version "${lol_ccache_version}")
  execute_process(
    COMMAND git -C ${CMAKE_SOURCE_DIR} rev-parse --path-format=absolute --git-common-dir
    OUTPUT_VARIABLE lol_git_common_dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(CMAKE_MATCH_1 VERSION_LESS 4.8)
    message(STATUS "lol: ccache ${CMAKE_MATCH_1} is older than 4.8: worktrees do not share hits")
  elseif(lol_git_common_dir)
    get_filename_component(lol_ccache_base ${lol_git_common_dir} DIRECTORY)
    list(APPEND CMAKE_CXX_COMPILER_LAUNCHER base_dir=${lol_ccache_base} hash_dir=false)
    # A PCH is an input of every compile: its defines and timestamps vary run to run, its content
    # does not (ccache manual, "Precompiled headers").
    if(LOL_PCH)
      list(APPEND CMAKE_CXX_COMPILER_LAUNCHER
        sloppiness=pch_defines,time_macros,include_file_mtime,include_file_ctime)
    endif()
  endif()
endif()

# ---- linker ------------------------------------------------------------------------------
if(LOL_USE_MOLD AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # CMake >= 3.29 could use CMAKE_LINKER_TYPE; this works on 3.28 too.
  find_program(LOL_MOLD mold)
  find_program(LOL_LLD ld.lld)
  if(LOL_MOLD)
    target_link_options(lol_options INTERFACE -fuse-ld=mold)
  elseif(LOL_LLD)
    target_link_options(lol_options INTERFACE -fuse-ld=lld)
    message(STATUS "lol: mold not found, linking with lld")
  else()
    message(STATUS "lol: neither mold nor lld found, linking with the default linker")
  endif()
endif()

# ---- split DWARF ---------------------------------------------------------------------------
# Debug info goes to .dwo files beside the objects: the linker no longer copies it, so a one-file
# edit relinks lol_tests faster. ccache caches the .dwo too.
if(LOL_SPLIT_DWARF AND NOT APPLE) # which leaves it in the objects by itself
  target_compile_options(lol_options INTERFACE $<$<CONFIG:Debug>:-gsplit-dwarf>)
endif()

# ---- thin archive --------------------------------------------------------------------------
# Every build but a release one: liblol_core.a lists its objects instead of holding a copy of each
# (230 to 310 MB in the sanitizer builds). A full archive is rewritten whole after every one-file
# edit. mold and lld ignore an archive's symbol index, and GNU ar takes seconds to make it, so they
# get none; the default linker needs it. Release keeps CMake's own rules: it links with LTO. So does
# macOS: neither its ar nor its linker knows a thin archive.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT APPLE)
  set(lol_ar_index s)
  if(LOL_USE_MOLD AND (LOL_MOLD OR LOL_LLD))
    set(lol_ar_index S)
  endif()
  set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> qc${lol_ar_index} --thin <TARGET> <LINK_FLAGS> <OBJECTS>")
  set(CMAKE_CXX_ARCHIVE_APPEND "<CMAKE_AR> q${lol_ar_index} --thin <TARGET> <LINK_FLAGS> <OBJECTS>")
  set(CMAKE_CXX_ARCHIVE_FINISH "")
endif()
