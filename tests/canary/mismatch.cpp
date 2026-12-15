// Proves ASan still catches a new[]/delete mismatch at runtime, on every compiler, although GCC's
// compile-time -Wmismatched-new-delete is off (GCC bug 109224, see CMakeLists.txt). ctest expects
// the alloc-dealloc-mismatch report.

namespace {
// volatile: the compiler cannot pair the new[] with the delete at compile time, so the runtime
// check is what fires.
int* volatile block = nullptr; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
} // namespace

int main() {
    block = new int[16]{}; // NOLINT(cppcoreguidelines-owning-memory)
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory,clang-analyzer-unix.MismatchedDeallocator)
    delete block; // the planted mismatch
    return 0;
}
