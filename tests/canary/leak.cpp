// Proves the asan preset fails a run that leaks: ctest expects the report.

namespace {
// volatile: the compiler may not elide the allocation or the store that drops it.
int* volatile sink = nullptr;
} // namespace

int main() {
    sink = new int[16]{}; // NOLINT(cppcoreguidelines-owning-memory): the leak is the point
    sink = nullptr;
    return 0;
}
