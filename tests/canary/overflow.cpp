// Proves the asan preset instruments memory accesses: ctest expects the heap-buffer-overflow
// report. (The leak canary alone would pass with only the ASan runtime linked and no
// instrumentation.)

namespace {
// volatile: the compiler may not fold the out-of-bounds read away.
volatile int index_past_end = 16; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
} // namespace

int main() {
    auto* block = new int[16]{}; // NOLINT(cppcoreguidelines-owning-memory)
    const int value = block[index_past_end];
    delete[] block;
    return value;
}
