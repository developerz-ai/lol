// The static musl release only (CMakeLists.txt, LOL_FULLY_STATIC). There GCC's start-up object
// registers .eh_frame with the unwinder: a walk over all 1.2 MiB of it before main(), then a sort
// of every entry at the first throw. Neither is needed: the binary carries the linker's sorted table
// (PT_GNU_EH_FRAME), which the unwinder finds by itself when nothing is registered. The linker sends
// both calls here (--wrap, --defsym). `used` keeps the function through LTO, which cannot see those
// references: without it the binary crashes at start.
//
// One function stands in for both: it ignores the second argument of __register_frame_info, and its
// null is what __deregister_frame_info returns for a table it does not know. The start-up object
// uses neither result.
extern "C" [[gnu::used]] void* lol_no_frame_table(const void* /*eh_frame*/) {
    return nullptr;
}
