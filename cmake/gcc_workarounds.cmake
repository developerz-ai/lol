# GCC false positives in third-party headers that every module would otherwise silence on its own.
# Each entry is scoped as narrowly as the bug, names the bug, and says what still catches the real
# defect. Remove an entry when the CI compiler no longer has the bug.

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  return()
endif()

set(lol_optimized "$<NOT:$<CONFIG:Debug>>")

# -Wmismatched-new-delete: GCC inlines Asio's awaitable frame allocator (operator new on the
# coroutine frame, recycled through aligned_alloc) and then pairs the inlined allocation with the
# frame's sized delete, reporting a mismatch inside boost/asio (GCC bug 109224,
# https://gcc.gnu.org/bugzilla/show_bug.cgi?id=109224). It needs inlining, so -O0 builds keep the
# warning. A real mismatch in lol still fails: Clang's -Wmismatched-new-delete in the clang CI
# job, and ASan's alloc-dealloc-mismatch at run time on both (tests/canary/mismatch.cpp).
target_compile_options(lol_options INTERFACE $<${lol_optimized}:-Wno-mismatched-new-delete>)

# -Wnull-dereference: runs after inlining, and under -fsanitize=thread at -O1 and above it flags
# Asio's strand and executor comparisons (a pointer the instrumentation made look nullable) in
# boost/asio, where a pragma in a system header cannot reach it. Off only in the GCC TSan build:
# the GCC ASan and Debug builds and both Clang builds keep the warning for lol's own code.
if(LOL_SANITIZE MATCHES "thread")
  target_compile_options(lol_options INTERFACE $<${lol_optimized}:-Wno-null-dereference>)
endif()
