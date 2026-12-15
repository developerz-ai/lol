// Proves a real new[]/delete mismatch in lol's own code still fails while GCC's
// -Wmismatched-new-delete is off in optimized builds (cmake/gcc_workarounds.cmake): ASan's
// alloc-dealloc-mismatch check catches it at run time on both compilers. ctest expects the report.

namespace {
// volatile: neither compiler may see through the pointer and fold the pair away.
int* volatile block = nullptr; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
} // namespace

int main() {
    block = new int[16]{}; // NOLINT(cppcoreguidelines-owning-memory)
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory,clang-analyzer-unix.MismatchedDeallocator)
    delete block; // the mismatch is the point: new[] freed with delete
    return 0;
}
