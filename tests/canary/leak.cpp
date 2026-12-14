// Proves the asan preset fails a run that leaks: ctest expects the report.
// LSan scans conservatively, so a stale register or stack slot can still point at the last block;
// leaking many blocks guarantees most of them are unreachable.

namespace {
// volatile: the compiler may not elide the allocations or the stores that drop them.
int* volatile sink = nullptr; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
} // namespace

int main() {
    for (int i = 0; i < 64; ++i) {
        sink = new int[16]{}; // NOLINT(cppcoreguidelines-owning-memory): the leak is the point
    }
    sink = nullptr;
    return 0;
}
